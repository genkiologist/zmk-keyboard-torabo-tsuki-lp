// SPDX-License-Identifier: GPL-2.0-or-later
//
// アプリ直結: iPhone・iPad のアプリが使っている間だけ、キーとトラックボールを
// HID（iOS から見たキーボード）ではなく専用の GATT 特性で渡す。
// iOS はキー入力だと分からないので、⌘Tab などを先に取られない。
//
// 報告（notify）: [種類][HID レポートの中身そのまま]
//   0 = 直結を終えた（相手は全部離す） / 1 = キーボード [修飾][予約][キー...]
//   2 = コンシューマ [usage...]       / 3 = マウス [ボタン][dx][dy][縦][横]（int16 LE）
// 制御（write）: [1][相手の OS: 0=Mac 1=Windows] = 始める・続ける（1秒ごと） / [0] = やめる
// 書き込みが LINK_TIMEOUT 途切れるか切断したら、自動で普通のキーボードに戻る。

#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/logging/log.h>

#include <zmk/ble.h>
#include <zmk/endpoints.h>
#include <zmk/event_manager.h>
#include <zmk/events/ble_active_profile_changed.h>
#include <zmk/hid.h>
#include <zmk/hog.h>
#include <zmk/keymap.h>

LOG_MODULE_REGISTER(app_link, CONFIG_ZMK_LOG_LEVEL);

#define APP_LINK_UUID(num) BT_UUID_128_ENCODE(num, 0xd47c, 0x4b8e, 0xabba, 0x98b655239527)
#define LINK_TIMEOUT K_MSEC(4000)

// keymap.keymap の OsWin / OsIos（bt_win・bt_iph・bt_ipad のマクロが切り替える）
#define LAYER_OS_WIN 14
#define LAYER_OS_IOS 15

enum { MSG_STOPPED = 0, MSG_KEYBOARD = 1, MSG_CONSUMER = 2, MSG_MOUSE = 3 };

#define MAX_BODY                                                                                   \
    MAX(MAX(sizeof(struct zmk_hid_keyboard_report_body),                                           \
            sizeof(struct zmk_hid_consumer_report_body)),                                          \
        sizeof(struct zmk_hid_mouse_report_body))

struct link_msg {
    uint8_t len; // type を含む
    uint8_t type;
    uint8_t body[MAX_BODY];
} __packed;

extern struct k_work_q hog_work_q; // hog.c（HID と同じ送信スレッドを使う）

K_MSGQ_DEFINE(link_msgq, sizeof(struct link_msg), 40, 1);

static atomic_t link_on;                // 送信先を切り替え中か
static atomic_t want_on, want_os;       // 制御の書き込みが頼んだ状態
static struct bt_conn *link_conn;       // 直結の相手（system workqueue でだけ変える）
static struct k_spinlock conn_lock;
static int link_profile;
static bool saved_ios, saved_win;

static ssize_t write_ctrl(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf,
                          uint16_t len, uint16_t offset, uint8_t flags);

// 名前順に並ぶので zz_ を付けて最後に置く。HID などのハンドル番号を変えず、
// ペアリング済みの Windows・Mac・iPhone が覚えている番号をそのまま使えるようにする
BT_GATT_SERVICE_DEFINE(
    zz_app_link_svc, BT_GATT_PRIMARY_SERVICE(BT_UUID_DECLARE_128(APP_LINK_UUID(0x31fa8200))),
    BT_GATT_CHARACTERISTIC(BT_UUID_DECLARE_128(APP_LINK_UUID(0x31fa8201)), BT_GATT_CHRC_NOTIFY,
                           BT_GATT_PERM_NONE, NULL, NULL, NULL),
    BT_GATT_CCC(NULL, BT_GATT_PERM_READ_ENCRYPT | BT_GATT_PERM_WRITE_ENCRYPT),
    BT_GATT_CHARACTERISTIC(BT_UUID_DECLARE_128(APP_LINK_UUID(0x31fa8202)), BT_GATT_CHRC_WRITE,
                           BT_GATT_PERM_WRITE_ENCRYPT, NULL, write_ctrl, NULL));

#define REPORT_ATTR (&zz_app_link_svc.attrs[2])

static struct bt_conn *link_conn_ref(void) {
    k_spinlock_key_t k = k_spin_lock(&conn_lock);
    struct bt_conn *c = link_conn ? bt_conn_ref(link_conn) : NULL;
    k_spin_unlock(&conn_lock, k);
    return c;
}

static void link_conn_set(struct bt_conn *c) { // c の参照を受け取る
    k_spinlock_key_t k = k_spin_lock(&conn_lock);
    struct bt_conn *old = link_conn;
    link_conn = c;
    k_spin_unlock(&conn_lock, k);
    if (old) {
        bt_conn_unref(old);
    }
}

// ---- 送信 ----

static void link_tx(struct k_work *work) {
    struct link_msg m;
    while (k_msgq_get(&link_msgq, &m, K_NO_WAIT) == 0) {
        struct bt_conn *conn = link_conn_ref();
        if (!conn) {
            continue;
        }
        struct bt_gatt_notify_params p = {.attr = REPORT_ATTR, .data = &m.type, .len = m.len};
        int err = bt_gatt_notify_cb(conn, &p);
        if (err) {
            LOG_DBG("notify failed %d", err);
        }
        bt_conn_unref(conn);
        // 終わりを送ったら接続の参照を手放す（切断後に残すと接続枠を塞ぐ）
        if (m.type == MSG_STOPPED && !atomic_get(&link_on)) {
            link_conn_set(NULL);
        }
    }
}
K_WORK_DEFINE(link_tx_work, link_tx);

static int link_send(uint8_t type, const void *body, size_t len) {
    struct link_msg m = {.len = len + 1, .type = type};
    if (len) {
        memcpy(m.body, body, len);
    }
    // マウスの動きは詰まったら捨てる。キーは古いものを押し出してでも最新の状態を入れる
    int err = k_msgq_put(&link_msgq, &m, type == MSG_MOUSE ? K_NO_WAIT : K_MSEC(100));
    if (err && type != MSG_MOUSE) {
        struct link_msg old;
        k_msgq_get(&link_msgq, &old, K_NO_WAIT);
        err = k_msgq_put(&link_msgq, &m, K_NO_WAIT);
    }
    k_work_submit_to_queue(&hog_work_q, &link_tx_work);
    return err;
}

int __real_zmk_hog_send_keyboard_report(struct zmk_hid_keyboard_report_body *r);
int __real_zmk_hog_send_consumer_report(struct zmk_hid_consumer_report_body *r);

int __wrap_zmk_hog_send_keyboard_report(struct zmk_hid_keyboard_report_body *r) {
    return atomic_get(&link_on) ? link_send(MSG_KEYBOARD, r, sizeof(*r))
                                : __real_zmk_hog_send_keyboard_report(r);
}

int __wrap_zmk_hog_send_consumer_report(struct zmk_hid_consumer_report_body *r) {
    return atomic_get(&link_on) ? link_send(MSG_CONSUMER, r, sizeof(*r))
                                : __real_zmk_hog_send_consumer_report(r);
}

#if IS_ENABLED(CONFIG_ZMK_POINTING)
int __real_zmk_hog_send_mouse_report(struct zmk_hid_mouse_report_body *r);

int __wrap_zmk_hog_send_mouse_report(struct zmk_hid_mouse_report_body *r) {
    return atomic_get(&link_on) ? link_send(MSG_MOUSE, r, sizeof(*r))
                                : __real_zmk_hog_send_mouse_report(r);
}
#endif

// ---- 切り替え（system workqueue。キーの処理と同じスレッドなので競合しない） ----

static void link_timeout(struct k_work *work);
K_WORK_DELAYABLE_DEFINE(link_timeout_work, link_timeout);

// 切り替える前の送り先に「全部離した」を送る
static void release_all(void) {
    zmk_endpoints_clear_current();
#if IS_ENABLED(CONFIG_ZMK_POINTING)
    zmk_endpoints_send_mouse_report();
#endif
}

static void set_layer(uint8_t layer, bool on) {
    if (zmk_keymap_layer_active(layer) == on) {
        return;
    }
    if (on) {
        zmk_keymap_layer_activate(layer);
    } else {
        zmk_keymap_layer_deactivate(layer);
    }
}

static void link_stop(bool restore_layers) {
    if (!atomic_get(&link_on)) {
        return;
    }
    release_all();
    link_send(MSG_STOPPED, NULL, 0);
    atomic_set(&link_on, 0);
    k_work_cancel_delayable(&link_timeout_work);
    if (restore_layers) {
        set_layer(LAYER_OS_WIN, saved_win);
        set_layer(LAYER_OS_IOS, saved_ios);
    }
    LOG_INF("app link off");
}

static void link_timeout(struct k_work *work) { link_stop(true); }

static void link_apply(struct k_work *work) {
    if (!atomic_get(&want_on)) {
        link_stop(true);
        return;
    }

    struct bt_conn *conn = zmk_ble_active_profile_conn();
    if (!conn) {
        return;
    }
    if (!bt_gatt_is_subscribed(conn, REPORT_ATTR, BT_GATT_CCC_NOTIFY)) {
        bt_conn_unref(conn);
        return;
    }

    bool win = atomic_get(&want_os) == 1;
    if (!atomic_get(&link_on)) {
        release_all(); // iOS 側に押しっぱなしを残さない
        saved_ios = zmk_keymap_layer_active(LAYER_OS_IOS);
        saved_win = zmk_keymap_layer_active(LAYER_OS_WIN);
        link_profile = zmk_ble_active_profile_index();
        link_conn_set(conn);
        atomic_set(&link_on, 1);
        LOG_INF("app link on");
    } else {
        link_conn_set(conn);
        // 直結中に BT の選択マクロが OsIos を立て直すことがある。戻し先として覚えて下ろす
        if (zmk_keymap_layer_active(LAYER_OS_IOS)) {
            saved_ios = true;
            saved_win = false;
        }
    }
    set_layer(LAYER_OS_IOS, false);
    set_layer(LAYER_OS_WIN, win);
    k_work_reschedule(&link_timeout_work, LINK_TIMEOUT);
}
K_WORK_DEFINE(link_apply_work, link_apply);

static ssize_t write_ctrl(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf,
                          uint16_t len, uint16_t offset, uint8_t flags) {
    const uint8_t *b = buf;
    if (offset != 0) {
        return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
    }
    if (len < 1 || b[0] > 1) {
        return BT_GATT_ERR(BT_ATT_ERR_VALUE_NOT_ALLOWED);
    }

    // いま選んでいる接続先からの頼みだけを受ける
    struct bt_conn *active = zmk_ble_active_profile_conn();
    bool mine = active == conn;
    if (active) {
        bt_conn_unref(active);
    }
    if (!mine) {
        return BT_GATT_ERR(BT_ATT_ERR_WRITE_NOT_PERMITTED);
    }

    atomic_set(&want_os, len > 1 ? b[1] : 0);
    atomic_set(&want_on, b[0]);
    k_work_submit(&link_apply_work);
    return len;
}

// 接続先の切り替え・切断
static int link_profile_listener(const zmk_event_t *eh) {
    if (atomic_get(&link_on)) {
        bool same = zmk_ble_active_profile_index() == link_profile;
        if (!same || !zmk_ble_active_profile_is_connected()) {
            // 別の接続先へ移ったときは、OS のレイヤーは選択マクロが決める
            link_stop(same);
        }
    }
    return ZMK_EV_EVENT_BUBBLE;
}
ZMK_LISTENER(app_link, link_profile_listener);
ZMK_SUBSCRIPTION(app_link, zmk_ble_active_profile_changed);
