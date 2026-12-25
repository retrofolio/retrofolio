#pragma once

#include <stdint.h>
#include <cstddef>

class BleKbdHost {
    public:
    enum class State : uint8_t {
        Idle = 0,          // No saved bonds; scanning stopped
        WaitingReconnect,  // Waiting for a bonded keyboard to power on
        PairingScan,       // Actively scanning for a new keyboard (time-limited)
        Connecting,        // Connecting and performing BLE pairing/encryption
        Connected          // Connected and ready for key input
    };
    
    enum class Error : uint8_t {
        None = 0,
        PairingTimeout,
        ConnectFailed,
        AuthFailed,
        NoHidService,
        SubscribeFailed
    };
    
    enum class SpecialKey : uint8_t {
        None = 0,
        Enter,
        Backspace,
        Tab,
        Escape,
        Delete,
        Right,
        Left,
        Down,
        Up,
        CapsLock,
        NumLock,
        HankakuZenkaku,
        Muhenkan,
        Henkan,
        KatakanaHiragana,
        Kana,
        Eisu,
        F1, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12,
        PrintScreen,
        ScrollLock,
        Pause,
        Insert,
        Home,
        PageUp,
        End,
        PageDown,
        // Consumer Control (Media / System keys, Usage Page 0x0C)
        Power,
        BrightnessUp,
        BrightnessDown,
        MediaNext,
        MediaPrev,
        MediaStop,
        MediaPlayPause,
        VolumeMute,
        VolumeUp,
        VolumeDown,
        Calculator,
        AcSearch,
        AcHome,
        AcBack,
        AcForward,
        AcShowAllWindows
    };
    
    enum class Layout : uint8_t {
        US = 0,
        JIS
    };
    
    struct KeyEvent {
        char ascii;            // Decoded ASCII on key-down (always 0 on key-up or non-printable/media keys)
        uint8_t keycode;       // Raw HID Usage ID (Page 0x07; 0 for consumer events)
        uint8_t modifier;      // Raw HID modifier bitmask
        SpecialKey special;    // Decoded special or media key enum (SpecialKey::None if unmapped)
        uint16_t consumerCode; // Non-zero when triggered by a Consumer Control (media) key
        bool pressed;          // True for key-down / press, false for key-up / release
        
        bool shiftPressed() const { return (modifier & 0x22) != 0; }
        bool ctrlPressed()  const { return (modifier & 0x11) != 0; }
        bool altPressed()   const { return (modifier & 0x44) != 0; }
        bool guiPressed()   const { return (modifier & 0x88) != 0; }
        bool isConsumer()   const { return consumerCode != 0; }
    };

    struct PairedDevice {
        char address[18]; // e.g., "aa:bb:cc:dd:ee:ff"
        char name[32];    // Saved device name (empty string if unknown)
        bool connected;   // True if currently connected
    };
    
    BleKbdHost();
    ~BleKbdHost();
    
    // Prevent instance copying
    BleKbdHost(const BleKbdHost&) = delete;
    BleKbdHost& operator=(const BleKbdHost&) = delete;
    
    // Initialize BLE host (enters WaitingReconnect if bonds exist, otherwise Idle)
    void begin(const char* hostName = "ESP32-BleHost", bool initBleStack = true);
    
    // --- Pairing & Connection Control (Non-blocking) ---
    void setPasscodePairing(bool enable);          // Enable 6-digit Passcode display (call before begin())
    bool getPasscodePairing() const;               // True if Passcode display mode is enabled
    void startPairing(uint32_t timeoutMs = 30000); // Start scanning for a new keyboard
    void cancelPairing();                          // Cancel active pairing scan or passcode wait
    void requestUnpair();                          // Delete managed keyboard bonds and return to Idle
    void dropLink();                               // D329 诊断：主动断开当前链路（复现掉线回连）
    /* D448：换 peer / 强制全量发现时作废 GATT 侧缓存（报告表 + 消费者 bitmap + 句柄）。
       同机重连不要调——那样会把 D446 省下的读表时间吐回去。 */
    void invalidateGattCache();
    bool hasSavedBond() const;                     // Check if at least one bond is saved
    int getPairedCount() const;                    // Get number of saved bonds
    bool getPairedDevice(int index, PairedDevice& outDevice) const; // Get saved device info by index

    // --- Status Queries (For UI) ---
    State getState() const;
    bool pollStateChange(State& outState);
    bool isConnected() const;
    uint32_t getPairingRemainingSec() const;       // Remaining seconds during PairingScan
    const char* getDeviceName() const;
    Error getLastError() const;
    bool pollPasscode(uint32_t& outPasscode);            // True once when a 6-digit passcode must be typed
    bool getActivePasscode(uint32_t& outPasscode) const; // True while waiting for passcode entry on keyboard
    
    // --- Key Input & LED Output ---
    bool pollEvent(KeyEvent& outEvent);
    char readChar();
    void setKeyReleaseEvents(bool enable);
    bool getKeyReleaseEvents() const;
    bool sendLedReport(uint8_t ledMask);
    
    // --- Keyboard Layout & Keypad Mode ---
    void setLayout(Layout layout);
    Layout getLayout() const;
    void setNumLock(bool enable);
    bool getNumLock() const;
    
    // --- Diagnostic & Raw HID Report Callbacks ---
    using RawReportCallback = void (*)(uint16_t handle, const uint8_t* data, size_t len);
    void setRawReportCallback(RawReportCallback cb);

    /* [D570] 丢键计数，供上层 /diag 读：
       rxNotify = 收到的 GATT 通知份数（每份报告只应 +1）
       emitDown/emitUp = 解析出的按下/抬起事件数
       qDrop    = 事件队列满、xQueueSend 失败的次数（这一下必丢字）
       判读：按键 N 次应有 rxNotify≈2N；emitDown 少于按键数说明解析层吞了；
       qDrop>0 说明组件内队列溢出。

       [D571] 追加四个字段，专查"解析层吞键"这条支路：
       rollover = 报告里出现 0x01..0x03（Keyboard ErrorRollOver / POSTFail /
                  ErrorUndefined）而整份被丢弃的份数。HID 规范里 ErrorRollOver
                  表示"同时按下超过 6 键、无法确定真实按键"，只能整份不信；
                  于是这一拍里所有键（含空格/回车/退格）一起消失——正好对上
                  "快速连打时缺字母，而且空格回车也丢"的现象。
       roKeys   = 这些被丢弃的报告里一共含多少个非零键码（即大概丢了几个键）。
       dupDown  = 报告里出现的键"上一份报告里也有"、被 prevKeys 去重跳过的次数。
                  释放报告丢失时，下一次同键按下会被当成"还按着"而忽略，就记在这里。
       lenBad   = 长度不认识（既非 2/7/8/11 字节）而被整份跳过的份数。
       长度分布 len2/len7/len8/len11 一并给出，用来确认报告格式没解析错。 */
    struct Stats {
        uint32_t rxNotify, emitDown, emitUp, qDrop;
        uint32_t rollover, roKeys, dupDown, lenBad;
        uint32_t len2, len7, len8, len11;
    };
    void getStats(Stats& out) const;
    /* [D571] 最近几次 rollover 报告的原文，给 /diag 打出来定位用。 */
    void getRolloverRaw(uint8_t out[4][8], uint8_t* lens, uint8_t* count) const;
    /* [D577] 当前实际协商到的连接间隔（ms）。用来确认"请求 15ms"有没有真的落地——
       键盘有权拒绝并回自己的参数，光看日志里那句 Requested 不能当真。未连接返回 0。 */
    uint16_t getConnItvlMs() const;

    // --- [fork1] 手工选设备：扫描列表 + 按地址连接 ---
    // 回调会在扫描期间对"每一条"广播各调一次（含无名字的定向广播），
    // 由上层决定是否显示；不去重、不自动连接。
    using ScanResultCallback = void (*)(const char* addr, uint8_t addrType,
                                        const char* name, int8_t rssi, bool hidService);
    void setScanResultCallback(ScanResultCallback cb);
    void startScanOnly(uint32_t durationMs);          // 只扫不连（列表用）
    void stopScanOnly();                              // 结束持续扫描，回到待机
    void connectTo(const char* addr, uint8_t addrType, const char* name); // 手工连接指定设备
    bool isPeerBondedHere(const char* addr, uint8_t addrType);             // 该地址是否已绑定
    void setRadioGuard(bool on);   // WiFi 起射频期间放宽 BLE 连接口径（D323）
    /* D375：待机静默。true=断开链路并彻底停扫（键盘自己睡了，扫描只是白烧电）；
       false=立刻恢复回连扫描（bonds>0 时头 20s 高占空比）。 */
    void setRadioOff(bool off);
    bool isRadioOff() const;

    using DebugLogCallback = void (*)(const char* message);
    void setDebugLogCallback(DebugLogCallback cb);

    private:
    struct Impl;
    Impl* impl_;
};
