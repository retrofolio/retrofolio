#include "BleKbdHost.h"
#include "internal/BleKbdHid.h"
#include "internal/BleKbdLabels.h"
#if defined(ARDUINO) && defined(BLE_KBD_HOST_DEBUG)
#include <Arduino.h>
#endif
#include <NimBLEDevice.h>
#include <esp_idf_version.h>
#include <esp_log.h>
#include <nvs.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <esp_random.h>
#include <host/ble_gatt.h>
#include <host/ble_gap.h>
#include <vector>

/* [D570] 丢键计数（进程内全局，只增不减；重启归零）。
   现场症状是"偶尔缺一个字母，空格/回车/退格也会丢"，需要分清是
   ①通知根本没进来 ②进来了但解析没产出按键 ③产出了但事件队列满丢掉。 */
static std::atomic<uint32_t> g_rxNotify{0};
static std::atomic<uint32_t> g_emitDown{0};
static std::atomic<uint32_t> g_emitUp{0};
static std::atomic<uint32_t> g_qDrop{0};

/* [D570] 事件队列满 = "这一下必丢字"。统一走这个宏才能在 /diag 里看见丢了多少。 */
#define KB_PUSH(q, e) \
    do { if (xQueueSend((q), (e), 0) != pdTRUE) g_qDrop.fetch_add(1, std::memory_order_relaxed); } while (0)

/* [D571] 解析层吞键的细分计数。
   D570 上机实测：down=254/490 与 key 完全相等、up 也对称、qdrop 与 qmax 全 0，
   说明"设备收到的键"一个不漏地走到了界面——喂进来的键码序列本身就缺字母。
   所以焦点转到"为什么同一份报告里有的键没被 parse 成事件"，三个嫌疑：
   ① 报告里出现 0x01..0x03（ErrorRollOver）→ 整份丢弃，一拍里的键全没；
   ② prevKeys 去重误杀（释放报告丢了，同键再按被当成"还按着"）；
   ③ 报告长度不认识（不是 2/7/8/11）→ 整份跳过。 */
static std::atomic<uint32_t> g_rollover{0};
static std::atomic<uint32_t> g_roKeys{0};
static std::atomic<uint32_t> g_dupDown{0};
static std::atomic<uint32_t> g_lenBad{0};
static std::atomic<uint32_t> g_len2{0};
static std::atomic<uint32_t> g_len7{0};
static std::atomic<uint32_t> g_len8{0};
static std::atomic<uint32_t> g_len11{0};
static uint8_t g_roRaw[4][8] = {};
static uint8_t g_roRawLen[4] = {};
static uint8_t g_roTotal = 0;   // 累计 rollover 次数（同时用作环形下标基准）

namespace {
    using blekbd::internal::ConsumerBitmapInfo;
    using blekbd::internal::addrTypeStr;
    using blekbd::internal::disconnectReasonStr;
    using blekbd::internal::parseConsumerBitmapFromReportMap;
    using blekbd::internal::reportTypeStr;

    const NimBLEUUID UUID_GAP_SERVICE((uint16_t)0x1800);
    const NimBLEUUID UUID_DEVICE_NAME((uint16_t)0x2A00);
    const NimBLEUUID UUID_HID_SERVICE((uint16_t)0x1812);
    const NimBLEUUID UUID_REPORT_MAP((uint16_t)0x2A4B);
    const NimBLEUUID UUID_BOOT_KB_INPUT((uint16_t)0x2A22);
    const NimBLEUUID UUID_BOOT_KB_OUTPUT((uint16_t)0x2A32);
    const NimBLEUUID UUID_HID_REPORT((uint16_t)0x2A4D);
    const NimBLEUUID UUID_PROTOCOL_MODE((uint16_t)0x2A4E);
    const NimBLEUUID UUID_REPORT_REF((uint16_t)0x2908);

    const char* NVS_NAMESPACE = "blekbdhost";
    const char* NVS_ENV_SIG_KEY = "_env_sig";
    const char* TAG = "BleKbdHost";

    // Normalize resolved address types (2: PUBLIC_ID, 3: RANDOM_ID) to base types (0: PUBLIC, 1: RANDOM)
    NimBLEAddress toBaseAddress(const NimBLEAddress& addr) {
        return NimBLEAddress(addr.toString(), addr.getType() & 0x01);
    }

    // Check if peer is bonded even if its address type changed after RPA resolution
    bool isPeerBonded(const NimBLEAddress& addr) {
        if (NimBLEDevice::isBonded(addr)) return true;
        NimBLEAddress baseAddr = toBaseAddress(addr);
        if (NimBLEDevice::isBonded(baseAddr)) return true;

        int count = NimBLEDevice::getNumBonds();
        std::string targetStr = addr.toString();
        for (int i = 0; i < count; i++) {
            if (NimBLEDevice::getBondedAddress(i).toString() == targetStr) {
                return true;
            }
        }
        return false;
    }

    // Strip colons and normalize hex to lowercase to fit within NVS 15-char key limit (12 chars)
    void makeNvsKey(const NimBLEAddress& addr, char outKey[13]) {
        std::string s = addr.toString();
        int j = 0;
        for (char c : s) {
            if (c != ':' && j < 12) {
                if (c >= 'A' && c <= 'F') {
                    c = static_cast<char>(c - 'A' + 'a');
                }
                outKey[j++] = c;
            }
        }
        outKey[j] = '\0';
    }

    uint32_t nowMs() {
        return static_cast<uint32_t>(esp_timer_get_time() / 1000ULL);
    }
    
    bool hasNvsKey(nvs_handle_t handle, const NimBLEAddress& addr) {
        char key[13];
        makeNvsKey(addr, key);
        if (key[0] == '\0') return false;
        size_t len = 0;
        return nvs_get_str(handle, key, nullptr, &len) == ESP_OK;
    }

    bool isPeerInNvs(const NimBLEAddress& addr) {
        nvs_handle_t handle;
        if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) {
            return false;
        }
        bool found = hasNvsKey(handle, addr);
        nvs_close(handle);
        return found;
    }

    // True only if bonded in NimBLE AND recorded in BleKbdHost's own NVS ledger
    bool isManagedPeerBonded(const NimBLEAddress& addr) {
        return isPeerBonded(addr) && isPeerInNvs(addr);
    }

    int countManagedBonds() {
        int total = NimBLEDevice::getNumBonds();
        if (total <= 0) return 0;
        nvs_handle_t handle;
        if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) {
            return 0;
        }
        int managed = 0;
        for (int i = 0; i < total; i++) {
            if (hasNvsKey(handle, NimBLEDevice::getBondedAddress(i))) {
                managed++;
            }
        }
        nvs_close(handle);
        return managed;
    }

    bool getManagedBondedAddress(int managedIndex, NimBLEAddress& outAddr) {
        if (managedIndex < 0) return false;
        int total = NimBLEDevice::getNumBonds();
        if (total <= 0) return false;
        nvs_handle_t handle;
        if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) {
            return false;
        }
        int cur = 0;
        bool found = false;
        for (int i = 0; i < total; i++) {
            NimBLEAddress candidate = NimBLEDevice::getBondedAddress(i);
            if (hasNvsKey(handle, candidate)) {
                if (cur == managedIndex) {
                    outAddr = candidate;
                    found = true;
                    break;
                }
                cur++;
            }
        }
        nvs_close(handle);
        return found;
    }

    int deleteManagedBonds() {
        int total = NimBLEDevice::getNumBonds();
        if (total <= 0) return 0;

        std::vector<NimBLEAddress> targets;
        nvs_handle_t handle;
        if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) == ESP_OK) {
            for (int i = 0; i < total; i++) {
                NimBLEAddress addr = NimBLEDevice::getBondedAddress(i);
                if (hasNvsKey(handle, addr)) {
                    targets.push_back(addr);
                }
            }
            nvs_close(handle);
        }

        int deleted = 0;
        for (const auto& addr : targets) {
            bool ok = NimBLEDevice::deleteBond(addr);
            if (!ok) {
                ok = NimBLEDevice::deleteBond(toBaseAddress(addr));
            }
            if (ok) deleted++;
        }
        return deleted;
    }

    // Record managed keyboard in NVS ledger (stores "" for nameless keyboards; skips write if unchanged)
    void savePeerRecordToNvs(const NimBLEAddress& addr, const char* name) {
        const char* val = name ? name : "";
        char key[13];
        makeNvsKey(addr, key);
        if (key[0] == '\0') return;

        char existing[32] = {0};
        nvs_handle_t handle;
        if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) == ESP_OK) {
            size_t len = sizeof(existing);
            esp_err_t err = nvs_get_str(handle, key, existing, &len);
            nvs_close(handle);
            if (err == ESP_OK && strcmp(existing, val) == 0) {
                return;
            }
        }

        if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) == ESP_OK) {
            if (nvs_set_str(handle, key, val) == ESP_OK) {
                nvs_commit(handle);
            }
            nvs_close(handle);
        }
    }

    /* [D460] 首选键盘的地址（NVS 键 "pref"）：解绑全清时一起擦掉，
       否则重启后又按旧首选去等一把已经不存在的键盘。 */
    void clearPreferredInNvs() {
        nvs_handle_t h;
        if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) == ESP_OK) {
            nvs_erase_key(h, "pref");
            nvs_commit(h);
            nvs_close(h);
        }
    }

    void loadPeerNameFromNvs(const NimBLEAddress& addr, char* outName, size_t maxLen) {
        if (!outName || maxLen == 0) return;
        outName[0] = '\0';
        char key[13];
        makeNvsKey(addr, key);
        nvs_handle_t handle;
        if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) == ESP_OK) {
            size_t len = maxLen;
            if (nvs_get_str(handle, key, outName, &len) != ESP_OK) {
                outName[0] = '\0';
            }
            nvs_close(handle);
        }
    }
        
    void removePeerNameFromNvs(const NimBLEAddress& addr) {
        char key[13];
        makeNvsKey(addr, key);
        nvs_handle_t handle;
        if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) == ESP_OK) {
            if (nvs_erase_key(handle, key) == ESP_OK) {
                nvs_commit(handle);
            }
            nvs_close(handle);
        }
    }

    void buildEnvSignature(char* out, size_t maxLen) {
#ifdef ARDUINO
        const char* fw = "ARD";
#else
        const char* fw = "IDF";
#endif
        snprintf(out, maxLen, "BkH1|%s|%s|%u",
                 fw,
                 esp_get_idf_version(),
                 static_cast<unsigned>(sizeof(struct ble_store_value_sec)));
    }

    /* [D456] 报告表缓存跟着一起清。以前解绑 / 换环境只擦 blekbdhost 这个命名空间，
       "bkmaps" 里的报告表就成了孤儿：RPA 键盘每轮广播地址都变 → 每轮写一条新 key，
       既永远命中不了，也永远没人删。 */
    void dropMapCacheAll() {
        nvs_handle_t h;
        if (nvs_open("bkmaps", NVS_READWRITE, &h) == ESP_OK) {
            nvs_erase_all(h);
            nvs_commit(h);
            nvs_close(h);
        }
    }

    void clearAllPeerNamesInNvs() {
        char sig[64];
        buildEnvSignature(sig, sizeof(sig));
        nvs_handle_t handle;
        if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) == ESP_OK) {
            if (nvs_erase_all(handle) == ESP_OK) {
                nvs_set_str(handle, NVS_ENV_SIG_KEY, sig);
                nvs_commit(handle);
            }
            nvs_close(handle);
        }
        dropMapCacheAll();
    }

    // Purge stale bonds when flashing across incompatible frameworks/IDF versions
    bool ensureNvsEnvCompatible(bool allowFullBondPurge,
                                char* outStored, size_t storedLen,
                                char* outExpected, size_t expectedLen,
                                int& outPurgedBonds) {
        outStored[0] = '\0';
        outPurgedBonds = 0;
        buildEnvSignature(outExpected, expectedLen);

        nvs_handle_t handle;
        bool match = false;
        if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) == ESP_OK) {
            size_t len = storedLen;
            if (nvs_get_str(handle, NVS_ENV_SIG_KEY, outStored, &len) == ESP_OK) {
                match = (strcmp(outStored, outExpected) == 0);
            }
            nvs_close(handle);
        }
        if (match) return false;

        if (allowFullBondPurge) {
            outPurgedBonds = NimBLEDevice::getNumBonds();
            if (outPurgedBonds > 0) {
                NimBLEDevice::deleteAllBonds();
            }
        } else {
            outPurgedBonds = deleteManagedBonds();
        }
        clearAllPeerNamesInNvs();
        return true;
    }
} // namespace

struct BleKbdHost::Impl : public NimBLEScanCallbacks, public NimBLEClientCallbacks {
    QueueHandle_t eventQueue = nullptr;
    SemaphoreHandle_t wakeSem = nullptr;
    TaskHandle_t taskHandle = nullptr;
    NimBLEClient* pClient = nullptr;
    NimBLERemoteCharacteristic* pLedOutChar = nullptr;

    NimBLEAddress targetAddress{};
    char candidateName[32] = {0};
    int candidateRssi = 0;
    std::atomic<bool> hasTarget{false};

    /* [D460] 自动回连的"首选"与"备选"。
       现场：机器上存了两把来自不同项目的键盘，谁先广播就连谁。用户在敲 A 把，机器却握
       着 B 把，表现就是"已连接、按键没反应"（键盘只往自己连上的主机发键）。
       口径：已保存的键盘才允许自动连；其中"上一次实际用过的那把"优先，其余已保存的只在
       首选 4s 内没出现时才接手。未保存的键盘永远不自动连，只能用户从扫描列表里手选。 */
    char     preferredAddr[18] = {0};   /* 上次连上的广播地址（NVS 键 "pref"） */
    bool     preferDefaultOnly = false; /* [D462] BT18 绑着时：只自动连它，其余键盘必须用户手选 */
    NimBLEAddress altAddr{};
    char     altName[32] = {0};
    int      altRssi = 0;
    std::atomic<uint32_t> altSeenMs{0};
    static constexpr uint32_t PREF_GRACE_MS = 4000;

    std::atomic<State> state{State::Idle};
    std::atomic<bool> stateChanged{true};
    std::atomic<Error> lastError{Error::None};
    std::atomic<uint32_t> pairingReqTimeoutMs{30000};
    std::atomic<TickType_t> pairingDeadlineTick{0};

    std::atomic<bool> pairRequested{false};
    std::atomic<bool> cancelPairRequested{false};
    std::atomic<bool> unpairRequested{false};
    std::atomic<bool> disconnectedFlag{false};
    /* D329：诊断用——主动断链路，验证"掉线后敲键盘能否自动回连" */
    std::atomic<bool> dropRequested{false};
    /* D375：待机静默（RadioOff）。键盘长时间不用会自己睡，待机时被动扫描也是白烧电，
       所以锁屏待机时断开链路 + 彻底停扫，唤醒后由上层再打开，重新走高占空比回连。 */
    std::atomic<bool> radioOff{false};
    bool radioOffApplied = false;
    /* D331：掉线后前 20s 高占空比扫描，之后回落 */
    bool hiDutyActive = false;
    TickType_t waitStartTick = 0;
    /* D409：回落档也连不上时再降一档深度静默，别整夜 40% 空口空扫。
       键盘被按醒的定向广播连发数秒，1s 周期里也能抓到，代价是最多晚 ~1s 回连。 */
    bool lowDutyActive = false;
    TickType_t lowDutyStartTick = 0;
    std::atomic<Layout> layout{Layout::US};
    std::atomic<bool> numLock{true}; // Default ON so numpad types digits out of the box
    std::atomic<bool> emitRelease{false};
    std::atomic<RawReportCallback> rawCallback{nullptr};
    std::atomic<DebugLogCallback> debugCallback{nullptr};

    /* [fork1] 手工选设备：只扫不连 + 扫描结果回调 */
    std::atomic<bool> scanOnly{false};
    std::atomic<ScanResultCallback> scanResultCb{nullptr};

    std::atomic<bool> passcodePairing{false};
    std::atomic<uint32_t> activePasscode{0};
    std::atomic<bool> passcodeActive{false};
    std::atomic<bool> passcodePending{false};
    std::atomic<bool> passcodeTriggeredInConn{false};
    std::atomic<bool> peerWasBondedBeforeConn{false};

    // Deferred peripheral connection parameters while GATT/HID setup is running
    std::atomic<bool> deferConnParams{false};
    std::atomic<bool> hasDeferredParams{false};
    std::atomic<uint16_t> deferredItvlMin{0};
    std::atomic<uint16_t> deferredItvlMax{0};
    std::atomic<uint16_t> deferredLatency{0};
    std::atomic<uint16_t> deferredTimeout{0};

    /* fork4（D323）：射频让位。
       实测断连 reason=0x208（supervision timeout）几乎只在 WiFi 起射频的那几秒发生：
       待机挂起时 WiFi 整个 stop，一按唤醒键就 start + STA 全信道扫描 + 换信道 + 关联，
       射频被 WiFi 长时间占住，BLE 连接事件被连续错过，4s 的 supervision timeout 撑不住。
       guard=true 时把连接口径放宽到 40..60ms / timeout 12s，扫描完再落回常态口径。 */
    std::atomic<bool> radioGuard{false};
    /* [D416] 本次开机是否已经成功连过一次键盘：决定密扫窗口（首次 150s / 之后 30s）。 */
    std::atomic<bool> everConnected{false};
    /* [D422] 下一次连接是否强制全量服务发现（清缓存）。只有缓存和实际句柄对不上时才置位。 */
    bool forceFullDiscover = false;
    /* [D448] 上层请求作废 GATT 缓存（换键盘）。只在 workerTask 里落地，
       避免主任务跨线程改 mapParsed / consumerBitmap 这些非原子字段。 */
    std::atomic<bool> cacheInvalidateReq{false};

    /* [D448] 四样一起清：报告表已解析标记、重试计数、消费者 bitmap 内容、消费者句柄。
       同机重连绝不能调——那会把 D446 省下的读表时间（0x2A4B 六次 Read Blob ≈1.2~1.35s）吐回去。 */
    void invalidateGattCache(const char* why) {
        mapParsed = false;
        mapTries = 0;
        consumerBitmap = ConsumerBitmapInfo{};
        consumerBitmapHandle = 0;
        if (why && why[0]) logf("[BLE] GATT cache cleared: %s", why);
    }

    /* [D449] 报告表按对端 MAC 缓存到 NVS：MTU 锁在 23，120B 要 6 次 Read Blob ≈1.15s，
       而这把键盘的报告表一辈子不变。仅存原始字节（不存句柄），解析仍走同一套 parser，
       parser 改了口径也不会用到旧结论。 */
    static void makeMapKey(const NimBLEAddress& a, char* out, size_t n)
    {
        std::string s = a.toString();
        size_t p = 0;
        out[p++] = 'm';
        for (char c : s) {
            if (c == ':' || c == '-') continue;
            if (p + 1 >= n) break;
            out[p++] = c;
        }
        out[p] = '\0';
    }

    bool loadMapCache(const NimBLEAddress& a, std::vector<uint8_t>& out)
    {
        char key[16];
        makeMapKey(a, key, sizeof(key));
        nvs_handle_t h;
        if (nvs_open("bkmaps", NVS_READONLY, &h) != ESP_OK) return false;
        size_t len = 0;
        bool ok = false;
        if (nvs_get_blob(h, key, nullptr, &len) == ESP_OK && len > 8 && len <= 512) {
            out.resize(len);
            if (nvs_get_blob(h, key, out.data(), &len) == ESP_OK) { out.resize(len); ok = true; }
        }
        nvs_close(h);
        return ok;
    }

    void saveMapCache(const NimBLEAddress& a, const uint8_t* data, size_t len)
    {
        if (!data || len == 0 || len > 512) return;
        char key[16];
        makeMapKey(a, key, sizeof(key));
        nvs_handle_t h;
        if (nvs_open("bkmaps", NVS_READWRITE, &h) != ESP_OK) return;
        if (nvs_set_blob(h, key, data, len) == ESP_OK) nvs_commit(h);
        nvs_close(h);
    }

    /* [D469] CCCD 句柄缓存（B′）。key = makeMapKey(addr) + "c"，值若干组
       {char_handle, cccd_handle}。用途：跳过 subscribe() 里那次惰性描述符发现
       （getDescriptor(0x2902) 未命中会触发 retrieveDescriptors()，实测 116~119ms/个）。
       cccd_handle: 0x0000 = 该特征确实没有 CCCD；0xFFFF = 写了但外设拒写。两者都跳过重跑。 */
    struct CccdEnt { uint16_t chr; uint16_t cccd; };
    static const int CCCD_CACHE_MAX = 6;

    /* ble_gattc_write_flat 的完成回调：只负责唤醒等待者。 */
    static int cccdWriteCb(uint16_t, const struct ble_gatt_error*, struct ble_gatt_attr*, void* arg)
    {
        auto* sem = static_cast<SemaphoreHandle_t*>(arg);
        if (sem && *sem) xSemaphoreGive(*sem);
        return 0;
    }

    void makeCccdKey(const NimBLEAddress& a, char* out, size_t n)
    {
        char base[16];
        makeMapKey(a, base, sizeof(base));
        snprintf(out, n, "%sc", base);
    }

    bool loadCccdCache(const NimBLEAddress& a, CccdEnt* out, int& n)
    {
        n = 0;
        char key[16];
        makeCccdKey(a, key, sizeof(key));
        nvs_handle_t h;
        if (nvs_open("bkmaps", NVS_READONLY, &h) != ESP_OK) return false;
        uint8_t buf[sizeof(CccdEnt) * CCCD_CACHE_MAX];
        size_t len = sizeof(buf);
        bool ok = false;
        if (nvs_get_blob(h, key, buf, &len) == ESP_OK && len >= sizeof(CccdEnt)) {
            n = (int)(len / sizeof(CccdEnt));
            if (n > CCCD_CACHE_MAX) n = CCCD_CACHE_MAX;
            memcpy(out, buf, sizeof(CccdEnt) * n);
            ok = true;
        }
        nvs_close(h);
        return ok;
    }

    void saveCccdCache(const NimBLEAddress& a, const CccdEnt* in, int n)
    {
        if (n <= 0 || n > CCCD_CACHE_MAX) return;
        char key[16];
        makeCccdKey(a, key, sizeof(key));
        nvs_handle_t h;
        if (nvs_open("bkmaps", NVS_READWRITE, &h) != ESP_OK) return;
        if (nvs_set_blob(h, key, in, sizeof(CccdEnt) * n) == ESP_OK) nvs_commit(h);
        nvs_close(h);
    }

    /* [D470] 丢缓存：只要本轮走了全量特征发现，句柄就可能整体平移，旧映射一律作废；
       解绑/重配对同理。放着不删的风险是"拿着旧句柄往别的属性上写 CCCD"——写得成功、
       却永远收不到包，比直接失败更难查。 */
    void clearCccdCache(const NimBLEAddress& a)
    {
        char key[16];
        makeCccdKey(a, key, sizeof(key));
        nvs_handle_t h;
        if (nvs_open("bkmaps", NVS_READWRITE, &h) != ESP_OK) return;
        if (nvs_erase_key(h, key) == ESP_OK) nvs_commit(h);
        nvs_close(h);
    }

    bool started = false;
    bool pairingMode = false;
    char peerName[32] = {0};
    char connectedAddrStr[18] = {0};
    char connectedIdAddrStr[18] = {0};
    uint8_t prevKeys[10] = {0};      // Supports up to 10 simultaneous keys
    uint16_t prevConsumer = 0;       // Tracks active 16-bit Consumer Control usage (array mode)
    uint32_t prevConsumerBitmap = 0; // Tracks active Consumer Control bits (bitmap mode)

    ConsumerBitmapInfo consumerBitmap{};
    uint16_t consumerBitmapHandle = 0;
    /* [D443] 报告表解析过的标记：整机运行期间不再重读（MTU=23，120B 报告表要 6 个
       Read Blob，实测 1.8~3.4s）。换键盘/重新配对时会复零。 */
    bool mapParsed = false;
    uint8_t mapTries = 0;

    Impl() {
        eventQueue = xQueueCreate(32, sizeof(KeyEvent));
        wakeSem = xSemaphoreCreateBinary();
    }

    ~Impl() {
        if (taskHandle) vTaskDelete(taskHandle);
        if (wakeSem) vSemaphoreDelete(wakeSem);
        if (eventQueue) vQueueDelete(eventQueue);
    }

    bool isDebugEnabled() const {
#ifdef BLE_KBD_HOST_DEBUG
        return true;
#else
        return debugCallback.load(std::memory_order_acquire) != nullptr;
#endif
    }

    void logf(const char* fmt, ...) const {
        auto cb = debugCallback.load(std::memory_order_acquire);
#ifndef BLE_KBD_HOST_DEBUG
        if (!cb) return;
#endif
        char buf[192];
        va_list args;
        va_start(args, fmt);
        vsnprintf(buf, sizeof(buf), fmt, args);
        va_end(args);

        if (cb) {
            cb(buf);
        }
#ifdef BLE_KBD_HOST_DEBUG
        else {
#ifdef ARDUINO
            Serial.println(buf);
#else
            printf("%s\n", buf);
#endif
        }
#endif
    }

    void notifyWorker() {
        if (wakeSem) xSemaphoreGive(wakeSem);
    }

    void setState(State next) {
        State prev = state.exchange(next, std::memory_order_acq_rel);
        if (prev != next) {
            stateChanged.store(true, std::memory_order_release);
        }
    }

    void clearPasscode() {
        passcodeActive.store(false, std::memory_order_release);
        passcodePending.store(false, std::memory_order_release);
        activePasscode.store(0, std::memory_order_release);
    }

    void clearDeferredConnParams() {
        deferConnParams.store(false, std::memory_order_release);
        hasDeferredParams.store(false, std::memory_order_release);
    }

    void abortConnectingIfNeeded() {
        if (started &&
            state.load(std::memory_order_acquire) == State::Connecting &&
            pClient && pClient->isConnected()) {
            pClient->disconnect();
        }
    }

    void checkAdvertisedDevice(const NimBLEAdvertisedDevice* advertisedDevice, bool isCompleteResult) {
        /* [fork1] 扫描期间把每一条广播都递给上层，供"可用键盘列表"使用。
           注意放在 hasTarget 判断之前：手工选设备时列表要一直更新。 */
        if (scanResultCb) {
            std::string nm = advertisedDevice->getName();
            scanResultCb(advertisedDevice->getAddress().toString().c_str(),
                         advertisedDevice->getAddress().getType(),
                         nm.c_str(),
                         advertisedDevice->getRSSI(),
                         advertisedDevice->isAdvertisingService(UUID_HID_SERVICE));
        }
        if (hasTarget.load(std::memory_order_acquire)) return;

        /* [fork1] 只扫不连模式：列表由用户挑选，绝不自动连。 */
        if (scanOnly.load(std::memory_order_acquire)) return;

        State cur = state.load(std::memory_order_acquire);
        bool match = false;

        if (cur == State::WaitingReconnect) {
            /* 已保存的键盘才自动连；其中"上次实际用过的那把"优先，
               其余已保存的只登记为备选（见 worker 循环里的 4s 宽限接手）。 */
            if (isManagedPeerBonded(advertisedDevice->getAddress())) {
                const std::string a = advertisedDevice->getAddress().toString();
                /* [D461] BT18 是默认绑定键盘：它一露面就直接连，不问"上次用过哪把"。
                   其余已保存的键盘仍只登记为备选，等 PREF_GRACE_MS 宽限。 */
                if (isDefaultPeerAddress(a)) {
                    /* [D461] BT18：默认绑定键盘，一露面就连，不问"上次用过哪把"。 */
                    match = true;
                } else if (preferDefaultOnly) {
                    /* [D462] BT18 还绑着 → 别的已保存键盘不自动连。
                       双键盘共存时"谁先广播连谁"正是"连着 B1、人在敲 BT18"的来源。 */
                } else if (preferredAddr[0] == '\0' || a == preferredAddr) {
                    match = true;
                } else {
                    altAddr = advertisedDevice->getAddress();
                    std::string nm = advertisedDevice->getName();
                    strncpy(altName, nm.c_str(), sizeof(altName) - 1);
                    altName[sizeof(altName) - 1] = '\0';
                    altRssi = advertisedDevice->getRSSI();
                    altSeenMs.store(nowMs(), std::memory_order_release);
                }
            }
        }
        /* [D460] PairingScan 一律不自动连：未保存的键盘只能由用户从"可用扫描"列表里主动选。
           原来是"见到任何 HID 键盘就立刻连"，两把键盘都在场时会连错那一把——
           连上了、设置里也写"已连接"，但用户敲的是另一把，于是按键全无反应。 */

        if (match) {
            targetAddress = advertisedDevice->getAddress();
            candidateRssi = advertisedDevice->getRSSI();
            std::string name = advertisedDevice->getName();
            strncpy(candidateName, name.c_str(), sizeof(candidateName) - 1);
            candidateName[sizeof(candidateName) - 1] = '\0';

            hasTarget.store(true, std::memory_order_release);
            NimBLEDevice::getScan()->stop();
            notifyWorker();
        }
    }

    void onDiscovered(const NimBLEAdvertisedDevice* advertisedDevice) override {
        checkAdvertisedDevice(advertisedDevice, false);
    }

    void onResult(const NimBLEAdvertisedDevice* advertisedDevice) override {
        checkAdvertisedDevice(advertisedDevice, true);
    }

    bool onConnParamsUpdateRequest(NimBLEClient* client, const ble_gap_upd_params* params) override {
        (void)client;
        if (!params) return true;

        /* fork3/fork4（D322/D323）：外设请求的省电参数不能照单全收。
           本机 WiFi STA 一直连着、SoftAP 还在 beacon，BLE 与 WiFi 抢同一颗射频。
           D323 现场取证：断连 reason=0x208（supervision timeout），且只在 WiFi 起射频
           那几秒发生——待机把 WiFi 整个 stop，一按唤醒键 start + 全信道扫描 + 换信道 +
           关联，射频被 WiFi 长时间占住，BLE 锚点被连续错过，4s timeout 直接撑不住。
           Keychron 还请求 7.5ms interval / Latency 30，密集锚点在这种 coex 下更容易漏。
           策略：只接受 interval 上限 ≥25ms、Latency ≤4、timeout ≥8s；不合规驳回，
           保持我们自己的口径（WiFi 起射频期间由 radioGuard 再放宽到 40..60ms / 12s）。 */
        uint16_t prefTout = 800;   // 8s
        uint16_t lat  = params->latency > 4 ? 4 : params->latency;
        uint16_t tout = params->supervision_timeout < prefTout ? prefTout : params->supervision_timeout;
        bool itvlTooFast = params->itvl_max < 20;   // < 25ms 视为过密
        bool needsSanitize = itvlTooFast ||
                             (lat != params->latency) ||
                             (tout != params->supervision_timeout);

        if ((deferConnParams.load(std::memory_order_acquire) && params->latency > 0) || needsSanitize) {
            deferredItvlMin.store(itvlTooFast ? 20 : params->itvl_min, std::memory_order_relaxed);
            deferredItvlMax.store(itvlTooFast ? 32 : params->itvl_max, std::memory_order_relaxed);
            deferredLatency.store(lat, std::memory_order_relaxed);
            deferredTimeout.store(tout, std::memory_order_relaxed);
            hasDeferredParams.store(true, std::memory_order_release);

            logf("[BLE] ConnParams Req: Interval=%.2f..%.2fms, Latency=%u, Timeout=%ums -> %s (itvl>=25ms, lat<=4, tout>=8s)",
                 params->itvl_min * 1.25f,
                 params->itvl_max * 1.25f,
                 (unsigned)params->latency,
                 (unsigned)(params->supervision_timeout * 10),
                 needsSanitize ? "Sanitized" : "Deferred");
            return false;
        }

        logf("[BLE] ConnParams Req: Interval=%.2f..%.2fms, Latency=%u, Timeout=%ums -> Accepted",
             params->itvl_min * 1.25f,
             params->itvl_max * 1.25f,
             (unsigned)params->latency,
             (unsigned)(params->supervision_timeout * 10));
        return true;
    }

    uint32_t onPassKeyDisplay(NimBLEConnInfo& connInfo) override {
        (void)connInfo;
        // Generate 6-digit passcode without leading zero (100000..999999)
        uint32_t code = 100000 + (esp_random() % 900000);
        passcodeTriggeredInConn.store(true, std::memory_order_release);
        activePasscode.store(code, std::memory_order_release);
        passcodeActive.store(true, std::memory_order_release);
        passcodePending.store(true, std::memory_order_release);
        logf("[SMP] Passcode Req  : %06lu (Peer=KeyboardOnly/KeyboardDisplay, MITM active)",
             (unsigned long)code);
        return code;
    }

    void onAuthenticationComplete(NimBLEConnInfo& connInfo) override {
        clearPasscode();
        bool enc  = connInfo.isEncrypted();
        bool auth = connInfo.isAuthenticated();
        bool bond = connInfo.isBonded();
        uint8_t keySize = connInfo.getSecKeySize();
        bool usedPasscode = passcodeTriggeredInConn.load(std::memory_order_acquire);
        bool wasPreBonded = peerWasBondedBeforeConn.load(std::memory_order_acquire);
        bool hostPasscode = passcodePairing.load(std::memory_order_acquire);

        const char* modeDesc = "Unknown";
        if (!enc) {
            modeDesc = "FAILED (Link Unencrypted)";
        } else if (usedPasscode && auth) {
            modeDesc = "Passcode Entry (MITM Protected, Peer=KeyboardOnly)";
        } else if (wasPreBonded && !usedPasscode) {
            modeDesc = auth ? "Saved Bond LTK Re-encryption (MITM Bond)"
                            : "Saved Bond LTK Re-encryption (Just Works Bond)";
        } else if (!auth) {
            modeDesc = hostPasscode
                ? "Just Works Fallback (Peer=NoInputNoOutput, Unauthenticated)"
                : "Just Works (Host=NoInputNoOutput, Unauthenticated)";
        } else {
            modeDesc = "Authenticated Pairing";
        }

        NimBLEAddress idAddr = connInfo.getIdAddress();
        logf("[SMP] Auth Complete : Encrypted=%d, Authenticated(MITM)=%d, Bonded=%d, KeySize=%u",
             enc ? 1 : 0, auth ? 1 : 0, bond ? 1 : 0, (unsigned)keySize);
        logf("[SMP] Effective Mode: %s", modeDesc);
        logf("[SMP] Identity Addr : %s (%s)",
             idAddr.toString().c_str(), addrTypeStr(idAddr.getType()));
    }

    void onDisconnect(NimBLEClient* client, int reason) override {
        (void)client;
        clearPasscode();
        clearDeferredConnParams();
        logf("[BLE] Disconnected  : reason=%d (0x%03X: %s)",
             reason, (unsigned)(reason & 0xFFF), disconnectReasonStr(reason));

        if (emitRelease.load(std::memory_order_acquire) && eventQueue) {
            for (size_t j = 0; j < sizeof(prevKeys); j++) {
                if (prevKeys[j] >= 0x04) {
                    KeyEvent rel = makeKeyRelease(0, prevKeys[j]);
                    KB_PUSH(eventQueue, &rel);
                }
            }
            if (prevConsumer != 0) {
                KeyEvent rel = makeConsumerRelease(prevConsumer);
                KB_PUSH(eventQueue, &rel);
            }
            if (prevConsumerBitmap != 0) {
                for (size_t bit = 0; bit < consumerBitmap.usageCount && bit < 32; bit++) {
                    if ((prevConsumerBitmap & (1UL << bit)) != 0 && consumerBitmap.usages[bit] != 0) {
                        KeyEvent rel = makeConsumerRelease(consumerBitmap.usages[bit]);
                        KB_PUSH(eventQueue, &rel);
                    }
                }
            }
        }
        pLedOutChar = nullptr;
        connectedAddrStr[0] = '\0';
        connectedIdAddrStr[0] = '\0';
        memset(prevKeys, 0, sizeof(prevKeys));
        prevConsumer = 0;
        prevConsumerBitmap = 0;
        /* [D443] consumerBitmapHandle 不在这里清：同一把键盘的属性句柄整机运行期间不变，
           留着它下次回连就能省掉逐个特征读 0x2908（每个 0.3~0.5s）。换键盘/解绑时才清。 */
        disconnectedFlag.store(true, std::memory_order_release);
        notifyWorker();
    }

    void stopScan() {
        hasTarget.store(false, std::memory_order_release);
        NimBLEScan* pScan = NimBLEDevice::getScan();
        if (pScan->isScanning()) {
            pScan->stop();
        }
    }

    /* [fork1] 手工连接指定设备（来自"可用键盘"列表）。 */
    void requestConnect(const NimBLEAddress& a, const char* nm) {
        scanOnly.store(false, std::memory_order_release);
        NimBLEScan* pScan = NimBLEDevice::getScan();
        if (pScan->isScanning()) pScan->stop();
        targetAddress = a;
        if (nm && nm[0]) {
            strncpy(candidateName, nm, sizeof(candidateName) - 1);
            candidateName[sizeof(candidateName) - 1] = '\0';
        } else {
            candidateName[0] = '\0';
        }
        /* 已绑定的设备走"重连"语义：不要去清它自己的 bond；没绑过的才是新配对。 */
        pairingMode = !isPeerBonded(a);
        hasTarget.store(true, std::memory_order_release);
        notifyWorker();
    }

    /* [D461] 随整机出货的那把键盘：BT18。所有固件里都是"默认绑定"——
       ①ble_kb 的已保存列表开机就把它补回去、且拒绝删除；
       ②这里再钉一层：只要 BT18 还绑着，它就是首选，永远压过"上次用过的那把"。
       用户明确要求：BT18 永远在保存列表里，这个默认绑定写进所有固件。 */
    static constexpr const char* kDefaultPeerAddr = "0f:0f:0f:f8:db:20";
    static constexpr const char* kDefaultPeerName = "BT18";

    bool isDefaultPeerAddress(const std::string& a) {
        std::string lower;
        lower.reserve(a.size());
        for (char c : a) lower.push_back((c >= 'A' && c <= 'F') ? (char)(c - 'A' + 'a') : c);
        return lower == kDefaultPeerAddr;
    }

    // Transition to WaitingReconnect or Idle depending on saved bonds
    void enterDefaultStandby() {
        /* [D460] 首选键盘的地址从 NVS 里读一次（首次进待机时加载）。 */
        if (preferredAddr[0] == '\0') {
            nvs_handle_t h;
            if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
                size_t len = sizeof(preferredAddr);
                if (nvs_get_str(h, "pref", preferredAddr, &len) != ESP_OK) preferredAddr[0] = '\0';
                nvs_close(h);
            }
        }
        /* [D461] 默认键盘优先：BT18 还绑着，就把首选钉成它，
           不管上一次实际连的是哪一把（双键盘场景下"上次用过"会把首选带到另一把上）。 */
        {
            NimBLEAddress defAddr(kDefaultPeerAddr, BLE_ADDR_PUBLIC);
            const bool defBonded = isManagedPeerBonded(defAddr) || isPeerBonded(defAddr);
            /* [D462] BT18 绑着 → 只自动连它。别的已保存键盘（比如另一项目的 Model B1）
               就算先广播也不许自动接：接了就是"连着 B1、人在敲 BT18、按键全无反应"。
               BT18 没绑（新机/清过 NVS）才退回"上次用过的那把"逻辑。 */
            preferDefaultOnly = defBonded;
            if (defBonded) {
                if (strncmp(preferredAddr, kDefaultPeerAddr, sizeof(preferredAddr)) != 0) {
                    strncpy(preferredAddr, kDefaultPeerAddr, sizeof(preferredAddr) - 1);
                    preferredAddr[sizeof(preferredAddr) - 1] = '\0';
                    logf("[BLE] Default peer : \"%s\" 常驻首选", kDefaultPeerName);
                }
            }
        }
        /* D375：待机静默期间不要自动开扫——回到 Idle 就停在这儿，等上层唤醒。 */
        if (radioOff.load(std::memory_order_acquire)) {
            pairingMode = false;
            scanOnly.store(false, std::memory_order_release);
            hasTarget.store(false, std::memory_order_release);
            hiDutyActive = false;
            lowDutyActive = false;
            stopScan();
            setState(State::Idle);
            return;
        }
        // Use low-duty passive scan during WaitingReconnect to minimize power consumption and heat
        pairingMode = false;
        scanOnly.store(false, std::memory_order_release);   /* [fork1] 回到自动模式 */
        hasTarget.store(false, std::memory_order_release);
        NimBLEScan* pScan = NimBLEDevice::getScan();
        int bonds = countManagedBonds();

        if (bonds > 0) {
            setState(State::WaitingReconnect);
            if (pScan->isScanning()) pScan->stop();
            pScan->clearResults();
            pScan->setActiveScan(false); // Passive scan (no SCAN_REQ transmissions)
            /* [D425] 回连就是满占空比：醒着的时候一直用 100/100 连续被动扫描，不再降档。
               省电的出口放在"待机"——自动睡眠时 ble_kb_radio_off() 会整条停扫，
               所以醒着这段没必要再抠占空比，换来"随手一按就连上"。 */
            pScan->setInterval(100);
            pScan->setWindow(100);
            pScan->setDuplicateFilter(0);
            pScan->start(0, false, true);
            hiDutyActive = true;
            lowDutyActive = false;
            waitStartTick = xTaskGetTickCount();
            logf("[BLE] Reconnect scan: full 100/100ms, dup filter off");
        } else {
            if (pScan->isScanning()) pScan->stop();
            setState(State::Idle);
        }
    }

    void enterPairingScan(uint32_t timeoutMs) {
        // Use high-duty active scan during the time-limited PairingScan window
        // to reliably capture HID Service UUID (0x1812) in Scan Responses
        if (pClient && pClient->isConnected()) {
            pClient->disconnect();
        }
        stopScan();

        pairingMode = true;
        hiDutyActive = false;                               /* D331：进配对扫描就别再回落参数 */
        lowDutyActive = false;                              /* D409：同上，深度静默档一并复位 */
        scanOnly.store(false, std::memory_order_release);   /* [fork1] 自动配对窗，不是手工挑 */
        lastError.store(Error::None, std::memory_order_release);
        TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(timeoutMs);
        pairingDeadlineTick.store(deadline, std::memory_order_release);

        setState(State::PairingScan);
        NimBLEScan* pScan = NimBLEDevice::getScan();
        pScan->clearResults();
        pScan->setActiveScan(true); // Active scan required to retrieve HID UUID
        pScan->setInterval(100);    // 100 ms scan interval
        pScan->setWindow(80);       // 80 ms scan window (80% duty cycle)
        /* D327：关掉重复广告过滤。原先是 filter_duplicates=1，同一地址只在会话里报一次，
           用户重新点扫描才"刷出来"新设备就是这个原因——射频侧的重复缓存不刷新
           （CONFIG_BT_CTRL_DUPL_SCAN_CACHE_REFRESH_PERIOD=0），后面再广播一律丢掉。 */
        pScan->setDuplicateFilter(0);
        pScan->start(0, false, true);
        logf("[BLE] PairingScan   : Active scan started (timeout=%lums)", (unsigned long)timeoutMs);
    }

    bool connectToTarget(const NimBLEAddress& addr, bool fromPairingScan) {
        clearPasscode();
        passcodeTriggeredInConn.store(false, std::memory_order_release);
        hasDeferredParams.store(false, std::memory_order_release);
        deferConnParams.store(true, std::memory_order_release);
        setState(State::Connecting);

        bool alreadyBonded = isPeerBonded(addr);
        if (fromPairingScan && alreadyBonded) {
            logf("[BLE] Clearing existing bond for %s before re-pairing", addr.toString().c_str());
            NimBLEDevice::deleteBond(addr);
            NimBLEDevice::deleteBond(toBaseAddress(addr));
            removePeerNameFromNvs(addr);
            alreadyBonded = false;
        }
        peerWasBondedBeforeConn.store(alreadyBonded, std::memory_order_release);

        logf("[BLE] Target Found  : name=\"%s\" addr=%s (%s) RSSI=%ddBm mode=%s",
             candidateName[0] ? candidateName : "(none)",
             addr.toString().c_str(),
             addrTypeStr(addr.getType()),
             candidateRssi,
             fromPairingScan ? "PairingScan" : "Reconnect");

        if (!pClient) {
            pClient = NimBLEDevice::createClient();
            pClient->setClientCallbacks(this, false);
            pClient->setConnectTimeout(6000);
        }

        /* [D413] 连接前先停扫：扫描窗口和连接事件抢同一个射频时隙。
           原来的成功路径没有 stopScan，连上之后 40%（60/150）被动扫描还在后台空转，
           键盘其实已经在发按键，但上报要等广播窗口让位，表现就是"已连接但导航键发卡、
           过一会儿才顺"——那会儿正好是 GATT 初始化做完、state 转 Connected。
           连接失败/超时仍会经 enterDefaultStandby 重新开扫，不丢回连能力。 */
        /* [D422] 保留属性缓存重连。原来 connect(addr) 默认 deleteAttributes=true，每次重连都把
           服务/特征表删掉重发现——一轮全量发现就是十几到几十个 ATT 往返，按 25~40ms 一个
           连接间隔算，正好对应"按一下键盘要等一两秒才跟手"。同一把键盘的句柄不会变，
           缓存直接复用，getService()/getCharacteristics() 就不再走 discovery。
           万一键盘换固件导致句柄错位，订阅会拿不到任何 Input Report，那时把
           forceFullDiscover 置回 true 断开重连一次，自动走全量发现兜底。 */
        stopScan();
        /* [D442] 回连超时从 6000ms 砍到 1200ms，并把库内建重试关掉。
           原口径里 connect 失败后有两条时间黑洞：
             ① 单次 connect 死等 6s，这 6 秒射频在"连接态"、扫描是停的，
                键盘这期间被按出来的广播全部错过；
             ② NimBLE 库对 0x3E（连接建立失败）默认 connectFailRetries=2，
                也就是一次 connect() 最坏 6s × 3 = 18s 全在瞎等。
           这就是"按一下没反应、再按一下跳两格、要按十下才连上"的物理来源。
           现在：回连单次 1200ms、重试 0 次（失败立刻回扫，靠 100/100 满占空被动扫
           接着吃同一轮广播的剩余包）；新配对保持 6000ms / 重试 2 次，因为要等人操作。 */
        if (pClient) {
            pClient->setConnectTimeout(fromPairingScan ? 6000 : 1200);
            pClient->setConnectRetries(fromPairingScan ? 2 : 0);
        }
        uint32_t tConn = nowMs();
        bool connected = pClient->connect(addr, forceFullDiscover);
        if (!connected && addr.getType() >= 2) {
            logf("[BLE] Retrying connect() with base address...");
            connected = pClient->connect(toBaseAddress(addr), forceFullDiscover);
        }
        if (!connected) {
            clearPasscode();
            clearDeferredConnParams();
            logf("[BLE] connect() failed after %ums (timeout=%ums, retries=%u)",
                 (unsigned)(nowMs() - tConn),
                 (unsigned)(fromPairingScan ? 6000 : 1200),
                 (unsigned)(fromPairingScan ? 2 : 0));
            if (!cancelPairRequested.load(std::memory_order_acquire) &&
                !unpairRequested.load(std::memory_order_acquire) &&
                !pairRequested.load(std::memory_order_acquire)) {
                lastError.store(Error::ConnectFailed, std::memory_order_release);
            }
            return false;
        }

        uint32_t linkUpMs = nowMs();
        if (isDebugEnabled()) {
            NimBLEConnInfo info = pClient->getConnInfo();
            logf("[BLE] Link Up       : MTU=%u, Interval=%.2fms, Latency=%u, Timeout=%ums",
                 (unsigned)pClient->getMTU(),
                 info.getConnInterval() * 1.25f,
                 (unsigned)info.getConnLatency(),
                 (unsigned)(info.getConnTimeout() * 10));
        }

        // Verify HID service (0x1812) exists before initiating pairing/encryption
        NimBLERemoteService* pHidSvc = pClient->getService(UUID_HID_SERVICE);
        /* [D443] 分段时间戳：把"link 到能打字"这 15s 拆开，看是加密、报告表读、
           还是特征/订阅在拖。日志环只有 128 条，所以只打 5 行。 */
        logf("[BLE] Timing      : link->svc %ums", (unsigned)(nowMs() - linkUpMs));
        if (!pHidSvc) {
            clearPasscode();
            clearDeferredConnParams();
            logf("[HID] Service 0x1812 not found; disconnecting");
            lastError.store(Error::NoHidService, std::memory_order_release);
            pClient->disconnect();
            return false;
        }

        // Encrypt and bond after confirming it is an HID device
        bool usePasscode = passcodePairing.load(std::memory_order_acquire);
        logf("[SMP] Requesting encryption (Host IO=%s, MITM=%d, PreBonded=%d)...",
             usePasscode ? "DisplayOnly" : "NoInputNoOutput",
             usePasscode ? 1 : 0,
             alreadyBonded ? 1 : 0);

        if (!pClient->secureConnection()) {
            clearPasscode();
            clearDeferredConnParams();
            logf("[SMP] secureConnection() failed or canceled");
            if (!cancelPairRequested.load(std::memory_order_acquire) &&
                !unpairRequested.load(std::memory_order_acquire) &&
                !pairRequested.load(std::memory_order_acquire)) {
                lastError.store(Error::AuthFailed, std::memory_order_release);
            }
            pClient->disconnect();
            return false;
        }
        clearPasscode();

        logf("[BLE] Timing      : link->enc %ums", (unsigned)(nowMs() - linkUpMs));

        /* [D466] 建链后立刻把连接间隔落到我们自己的 25..40ms。原来这一步要等 HID 全就绪
           （link->subs 之后）才做，整段特征发现 + 订阅都还在 50ms 的出厂间隔上跑——
           8 个特征 ≈2.4s、3 个 CCCD ≈1.2s，全是按拍数算的。提前落口径大约对半砍。
           注意这里只提前"落我们自己的参数"，不接受外设 <25ms 的请求（D323 的 0x208 教训），
           也不动 deferConnParams 的延迟位策略。 */
        /* [D471] 参数只下一次，避免"两次 updateConnParams 前一次还没落地"互踩
           （D470 实测 discovery burst 直接 FAILED，白等 2.7s）。 */
        /* [D577] 常态从 25.00..40.00ms 收到 15ms。
           依据：用户实测同一把键盘连手机基本不丢，连本机丢字母、而且丢的总是
           "刚打完就要松手"的最后一个字母。这类丢失的机制是——键盘在一个连接
           间隔里攒到"按下→抬起"两次状态变化时，廉价 HID 固件只发最新状态，
           于是 [e] 这份报告根本没上链路，设备侧再怎么排队也补不回来（D573 实测
           rx = down+up+dup 完全自洽，证明设备一个键都没吞）。
           间隔越短，一个 tap 被压进同一个间隔的概率越低：手机那侧常见就是
           15ms 或 7.5ms，这也解释了"手机不丢"。D323 拒绝的是外设要的 7.5ms
           （WiFi coex 下会 0x208 掉链），15ms 在 D466 的发现窗口里已经跑稳过。 */
        bool earlyFast = false;
        if (!radioGuard.load(std::memory_order_acquire)) {
            const bool willDiscover = pHidSvc && pHidSvc->getCharacteristics(false).empty();
            earlyFast = willDiscover;
            bool earlyOk = pClient->updateConnParams(6, 6, 0, 800);
            logf("[BLE] ConnParams    : early %s (15.00ms%s)",
                 earlyOk ? "Requested" : "FAILED",
                 willDiscover ? ", 发现窗口" : "");
        }

        // Resolve device name (Advertised -> NVS Cache -> GAP 0x2A00 -> MAC address)
        const char* nameSrc = "Advertised";
        if (candidateName[0] != '\0') {
            strncpy(peerName, candidateName, sizeof(peerName) - 1);
            peerName[sizeof(peerName) - 1] = '\0';
        } else {
            loadPeerNameFromNvs(addr, peerName, sizeof(peerName));
            if (peerName[0] == '\0') {
                NimBLEAddress idAddr = pClient->getConnInfo().getIdAddress();
                if (idAddr.toString() != addr.toString()) {
                    loadPeerNameFromNvs(idAddr, peerName, sizeof(peerName));
                }
            }
            if (peerName[0] != '\0') {
                nameSrc = "NVS Cache";
            } else {
                NimBLERemoteService* pGap = pClient->getService(UUID_GAP_SERVICE);
                NimBLERemoteCharacteristic* pNameChr = pGap ? pGap->getCharacteristic(UUID_DEVICE_NAME) : nullptr;
                std::string gapName = (pNameChr && pNameChr->canRead()) ? pNameChr->readValue() : "";
                if (!gapName.empty()) {
                    strncpy(peerName, gapName.c_str(), sizeof(peerName) - 1);
                    peerName[sizeof(peerName) - 1] = '\0';
                    nameSrc = "GAP 0x2A00";
                } else {
                    std::string mac = addr.toString();
                    strncpy(peerName, mac.c_str(), sizeof(peerName) - 1);
                    peerName[sizeof(peerName) - 1] = '\0';
                    nameSrc = "MAC Fallback";
                }
            }
        }
        logf("[BLE] Device Name   : \"%s\" (source=%s)", peerName, nameSrc);

        auto notifyCb = [this](NimBLERemoteCharacteristic* pChr, uint8_t* pData, size_t len, bool isNotify) {
            (void)isNotify;
            this->handleNotify(pChr->getHandle(), pData, len);
        };

        int subscribedCount = 0;
        int notifyCapable   = 0;   /* [D456] 有 canNotify 的 0x2A4D 个数，用来发现"部分订阅失败" */
        pLedOutChar = nullptr;
        const bool wantDebug = isDebugEnabled();

        /* [D459] 实验开关：每次连接强制全量特征发现 + 强制重读报告表。
           现场症状是"已连接、Subscribed=7、但一个通知都没来（[HID] Rx 计数为 0）"。
           一个能自圆其说的解释是：复用了上一轮连接遗留的 NimBLERemoteCharacteristic 对象，
           CCCD 写指向已失效的句柄——subscribe() 返回成功，键盘那边其实没被 arm。
           全量发现会把对象整批重建，等于把这条可能性排除掉。0 = 回到 D458 行为。 */
        /* [D465] D459 为排"复用旧特征对象"把这两条诊断强制打开（每条连接都走全量特征发现、
   并跳过 NVS 报告表缓存），代价是 link->subs 实测 5351ms——用户体感就是"亮屏后
   键盘要 6 秒才连上"。故障已定位为"连错键盘"，诊断开关回 0，恢复 D456 的快速路径。 */
#define BLE_FORCE_CHARDISC 0

        // Reset report state and event queue before enabling notifications
        memset(prevKeys, 0, sizeof(prevKeys));
        prevConsumer = 0;
        prevConsumerBitmap = 0;
        /* [D443] 报告表/Consumer 位图/句柄在整机运行期间不会变（同一把键盘、同一套属性），
           第一次连上解析过就别再重复读——MTU 被键盘锁在 23，一次 120 字节报告表要 6 个
           Read Blob、实测 1.8~3.4s，纯空转。 */
        if (!mapParsed) {
            consumerBitmap = ConsumerBitmapInfo{};
            consumerBitmapHandle = 0;
        }
        xQueueReset(eventQueue);

        /* [D443] 一次全量特征发现，之后全走本地查找。
           实测这把键盘（BT18）每个 GATT 发现/读长操作要 300ms~2.2s：
           原来是 getCharacteristic(0x2A4B)、getCharacteristic(0x2A4E)、
           再 getCharacteristics(true)、再 getCharacteristic(0x2A22)——
           四次各自触发一次 discover-by-uuid，光"发现"就 4~6s。
           现在只发现一次，其它全从这份列表里挑。 */
        /* [D446] 特征表只在"当前缓存是空的"时才重新发现。
           getCharacteristics(true) 每次都会 deleteServices + 重新 Read By Type：
           这把键盘一个发现 2.0~2.3s，而属性表在两次连接之间根本不会变（D422 已保留
           属性缓存）。D443 的坑是反过来用了 false，那时缓存里只有按 UUID 查过的两条，
           结果订阅不到——所以这里用"空才刷新"，两种情况都覆盖。 */
        const auto& charsCached = pHidSvc->getCharacteristics(false);
        const bool needCharDisc = charsCached.empty() || (BLE_FORCE_CHARDISC != 0);
        const auto& charsAll = needCharDisc ? pHidSvc->getCharacteristics(true) : charsCached;
        /* [D471] 发现窗口用完立刻回升到常态间隔。 */
        if (earlyFast && needCharDisc) {
            bool backOk = pClient->updateConnParams(6, 6, 0, 800);
            logf("[BLE] ConnParams    : burst back %s (15.00ms)",
                 backOk ? "Requested" : "FAILED");
        }
        logf("[BLE] Timing      : link->chars %ums (n=%u, %s, forced=%d)",
             (unsigned)(nowMs() - linkUpMs), (unsigned)charsAll.size(),
             needCharDisc ? "discovered" : "cached", (int)forceFullDiscover);
        NimBLERemoteCharacteristic* pMap = nullptr;
        NimBLERemoteCharacteristic* pProto = nullptr;
        NimBLERemoteCharacteristic* pBootIn = nullptr;
        for (auto* c : charsAll) {
            const NimBLEUUID& u = c->getUUID();
            if (!pMap && u.equals(UUID_REPORT_MAP))            pMap = c;
            else if (!pProto && u.equals(UUID_PROTOCOL_MODE))  pProto = c;
            else if (!pBootIn && u.equals(UUID_BOOT_KB_INPUT)) pBootIn = c;
        }

        // 1. Read Report Map (0x2A4B) once like macOS/Windows and parse Consumer bitmap layout
        if (!pMap) {
            logf("[HID] Report Map    : 0x2A4B not present");
        } else if (!pMap->canRead()) {
            logf("[HID] Report Map    : not readable");
        } else if (mapParsed) {
            logf("[HID] Report Map    : cached (Report ID=%d, %u bytes), skip read",
                 consumerBitmap.reportId, (unsigned)consumerBitmap.byteLen);
        } else {
            /* [D449] 先看 NVS 里有没有这把键盘的报告表：有就本地解析，省掉 6 次 Read Blob。
               [D456] 两处收口：
                 a) key 用身份地址。RPA 键盘每轮广播地址都换，用广播地址当 key 等于永远
                    读不到、还每轮往 NVS 堆一条孤儿 blob；这里在 secureConnection() 之后
                    取 getIdAddress()，只有它没填（首次配对的未绑定 RPA）才退回广播地址。
                 b) 重新配对 / 触发全量发现时强制重读：缓存里可能是键盘改表前的旧报告表。 */
            NimBLEAddress idAddrC = pClient->getConnInfo().getIdAddress();
            const NimBLEAddress& cacheAddr =
                (idAddrC.toString() != "00:00:00:00:00:00") ? idAddrC : addr;
            std::vector<uint8_t> mapVal;
            bool fromNvs = (BLE_FORCE_CHARDISC == 0) && (!forceFullDiscover && !fromPairingScan) && loadMapCache(cacheAddr, mapVal);
            if (fromNvs) {
                logf("[HID] Report Map    : %u bytes (NVS cache, handle=0x%04X)",
                     (unsigned)mapVal.size(), pMap->getHandle());
            } else {
                auto v = pMap->readValue();
                mapVal.assign(v.data(), v.data() + v.size());
                logf("[HID] Report Map    : %u bytes (handle=0x%04X)",
                     (unsigned)mapVal.size(), pMap->getHandle());
                if (!mapVal.empty()) saveMapCache(cacheAddr, mapVal.data(), mapVal.size());
            }
            size_t mapLen = mapVal.size();
            const uint8_t* mapBytes = mapVal.empty() ? nullptr
                                                     : reinterpret_cast<const uint8_t*>(mapVal.data());
            if (wantDebug && !fromNvs && mapLen > 0 && mapBytes) {
                char hexLine[80];
                for (size_t offset = 0; offset < mapLen; offset += 16) {
                    int pos = snprintf(hexLine, sizeof(hexLine), "[HID]   Map[%03u]:", (unsigned)offset);
                    size_t chunk = (mapLen - offset < 16) ? (mapLen - offset) : 16;
                    for (size_t k = 0; k < chunk && pos < (int)sizeof(hexLine) - 4; k++) {
                        pos += snprintf(hexLine + pos, sizeof(hexLine) - pos, " %02X", mapBytes[offset + k]);
                    }
                    logf("%s", hexLine);
                }
            }
            if (mapLen > 0 && mapBytes) {
                consumerBitmap = parseConsumerBitmapFromReportMap(mapBytes, mapLen);
                if (consumerBitmap.reportId >= 0 && consumerBitmap.byteLen > 0) {
                    mapParsed = true;
                    logf("[HID] Consumer Map  : Bitmap on Report ID=%d (%u bits mapped, %u bytes)",
                         consumerBitmap.reportId,
                         (unsigned)consumerBitmap.usageCount,
                         (unsigned)consumerBitmap.byteLen);
                } else {
                    /* [D449] 表里本来就没有 Consumer 位图——这就是结论，别再攒到第二次重连才认
                       （原来 mapTries 到 2 才 mapParsed，等于每次开机多读一遍 1.15s 的表）。 */
                    mapParsed = true;
                    logf("[HID] Consumer Map  : none in report map (%u B), parsed once and cached",
                         (unsigned)mapLen);
                }
            }
        }

        // 2. Set Protocol Mode to Report Mode (0x01)
        logf("[BLE] Timing      : link->map %ums", (unsigned)(nowMs() - linkUpMs));
        if (pProto && (pProto->canWriteNoResponse() || pProto->canWrite())) {
            uint8_t reportMode = 0x01;
            bool ok = pProto->writeValue(&reportMode, 1, !pProto->canWriteNoResponse());
            if (wantDebug) {
                NimBLEConnInfo pInfo = pClient->getConnInfo();
                logf("[HID] Protocol Mode : Report Mode (0x01) -> %s (t=+%lums, Interval=%.2fms, Latency=%u)",
                     ok ? "OK" : "FAILED",
                     (unsigned long)(nowMs() - linkUpMs),
                     pInfo.getConnInterval() * 1.25f,
                     (unsigned)pInfo.getConnLatency());
            }
        } else {
            logf("[HID] Protocol Mode : 0x2A4E not present (t=+%lums)",
                 (unsigned long)(nowMs() - linkUpMs));
        }

        // 3. Inspect and subscribe to Notify-capable Input Reports (0x2A4D)
        const bool needBitmapRef = (consumerBitmap.reportId >= 0 && consumerBitmap.byteLen > 0);
        /* [D469] B′ 数据层：按身份地址取 CCCD 句柄缓存；本轮有更新就在循环后整体回写。 */
        NimBLEAddress idAddrS = pClient->getConnInfo().getIdAddress();
        const NimBLEAddress cacheAddrS =
            (idAddrS.toString() != "00:00:00:00:00:00") ? idAddrS : addr;
        CccdEnt cccdCache[CCCD_CACHE_MAX];
        int cccdN = 0;
        bool cccdDirty = false;
        loadCccdCache(cacheAddrS, cccdCache, cccdN);
        /* [D470] 本轮若重建了属性表，旧句柄映射全部作废，从空表重攒。 */
        if (needCharDisc && cccdN > 0) {
            cccdN = 0;
            cccdDirty = true;
            logf("[HID] CCCD cache    : dropped (fresh discovery, handles may shift)");
        }
        const auto& chars = charsAll;
        for (auto* pChr : chars) {
            if (!pChr->getUUID().equals(UUID_HID_REPORT)) continue;

            int repId = -1;
            int repType = -1;
            char props[32] = {0};

            // Read 0x2908 only when binding a Consumer bitmap Report ID.
            // [D443] 原来只要 debug 开着就读，每个特征多 1~2 个 ATT 往返（还常带一次
            // 描述符发现）；回连越快越好，这条诊断不值这个价，出问题再临时打开。
            if (needBitmapRef && consumerBitmapHandle == 0 && pChr->canNotify()) {
                if (wantDebug) {
                    int p = 0;
                    if (pChr->canRead())            p += snprintf(props + p, sizeof(props) - p, "R ");
                    if (pChr->canWrite())           p += snprintf(props + p, sizeof(props) - p, "W ");
                    if (pChr->canWriteNoResponse()) p += snprintf(props + p, sizeof(props) - p, "WNR ");
                    if (pChr->canNotify())          p += snprintf(props + p, sizeof(props) - p, "N ");
                    if (pChr->canIndicate())        p += snprintf(props + p, sizeof(props) - p, "I ");
                    if (p > 0 && props[p - 1] == ' ') props[p - 1] = '\0';
                }

                NimBLERemoteDescriptor* pRef = pChr->getDescriptor(UUID_REPORT_REF);
                if (pRef) {
                    auto refVal = pRef->readValue();
                    const uint8_t* raw = reinterpret_cast<const uint8_t*>(refVal.data());
                    if (refVal.size() >= 2) {
                        repId   = raw[0];
                        repType = raw[1];
                    }
                }
            }

            if (pChr->canNotify()) {
                notifyCapable++;
                if (needBitmapRef && repType == 1 && repId == consumerBitmap.reportId) {
                    consumerBitmapHandle = pChr->getHandle();
                }

                /* [D469] B′：CCCD 句柄缓存的快路订阅。
                   subscribe() 里的 getDescriptor(0x2902) 是惰性发现，未命中会触发一次全量
                   retrieveDescriptors（实测 116~119ms/个）。缓存命中时只做两件事：
                   ① 把通知回调挂上（NimBLEClient.cpp:1205 判回调非空才分发，漏了就是
                      "连上但零收包"）② 直接按缓存句柄写 CCCD。任何一步不顺都回落标准路径。 */
                const uint16_t chrHdl = pChr->getHandle();
                uint16_t cachedCccd = 0;
                bool haveCache = false;
                for (int ci = 0; ci < cccdN; ci++) {
                    if (cccdCache[ci].chr == chrHdl) { cachedCccd = cccdCache[ci].cccd; haveCache = true; break; }
                }

                const uint32_t descT0 = nowMs();
                uint32_t descMs = 0;
                uint32_t wrMs = 0;
                bool subOk = false;
                bool fastSub = false;
                if (haveCache && cachedCccd != 0 && cachedCccd != 0xFFFF) {
                    pChr->setNotifyCallback(notifyCb);
                    uint8_t cval[2] = {0x01, 0x00};
                    SemaphoreHandle_t sem = xSemaphoreCreateBinary();
                    int rc = -1;
                    if (sem) {
                        rc = ble_gattc_write_flat(pClient->getConnInfo().getConnHandle(),
                                                  cachedCccd, cval, 2, cccdWriteCb, &sem);
                        if (rc == 0 && xSemaphoreTake(sem, pdMS_TO_TICKS(900)) != pdTRUE) rc = -2;
                        vSemaphoreDelete(sem);
                    }
                    if (rc == 0) { subOk = true; fastSub = true; }
                }
                if (!subOk) {
                    NimBLERemoteDescriptor* pCccd = pChr->getDescriptor(NimBLEUUID((uint16_t)0x2902));
                    descMs = nowMs() - descT0;
                    const uint32_t wrT0 = nowMs();
                    subOk = pChr->subscribe(true, notifyCb);
                    wrMs = nowMs() - wrT0;
                    /* 回填缓存：有 CCCD 记句柄；没有 CCCD 记 0（跳过）；写进 CCCD 但被外设
                       拒写记 0xFFFF（同样跳过，避免每轮都白跑一次描述符发现）。 */
                    uint16_t rec = 0;
                    if (pCccd) rec = subOk ? pCccd->getHandle() : (uint16_t)0xFFFF;
                    if (haveCache) {
                        for (int ci = 0; ci < cccdN; ci++)
                            if (cccdCache[ci].chr == chrHdl) { cccdCache[ci].cccd = rec; break; }
                    } else if (cccdN < CCCD_CACHE_MAX) {
                        cccdCache[cccdN].chr = chrHdl;
                        cccdCache[cccdN].cccd = rec;
                        cccdN++;
                    }
                    cccdDirty = true;
                    if (pCccd) logf("[HID]   CCCD handle : 0x%04X", pCccd->getHandle());
                }
                logf("[HID] Subscribe     : handle=0x%04X %s desc=%ums write=%ums -> %s",
                     chrHdl, fastSub ? "cached" : (haveCache ? "fallback" : "probe"),
                     (unsigned)descMs, (unsigned)wrMs, subOk ? "OK" : "FAILED");
                if (subOk) {
                    subscribedCount++;
                }
                if (wantDebug) {
                    if (repId >= 0) {
                        logf("[HID] Char 0x2A4D   : handle=0x%04X [%s] Ref(0x2908): ID=%d Type=%s(%d) -> %s",
                             pChr->getHandle(), props, repId, reportTypeStr(repType), repType,
                             subOk ? "Subscribed" : "Subscribe FAILED");
                    } else {
                        logf("[HID] Char 0x2A4D   : handle=0x%04X [%s] Ref(0x2908): none -> %s",
                             pChr->getHandle(), props, subOk ? "Subscribed" : "Subscribe FAILED");
                    }
                }
            } else if (wantDebug) {
                if (repId >= 0) {
                    logf("[HID] Char 0x2A4D   : handle=0x%04X [%s] Ref(0x2908): ID=%d Type=%s(%d)",
                         pChr->getHandle(), props, repId, reportTypeStr(repType), repType);
                } else {
                    logf("[HID] Char 0x2A4D   : handle=0x%04X [%s] Ref(0x2908): none",
                         pChr->getHandle(), props);
                }
            }
        }

        // 4. Fallback to Boot Keyboard Input (0x2A22) only if no 0x2A4D found
        if (cccdDirty) saveCccdCache(cacheAddrS, cccdCache, cccdN);
        if (subscribedCount > 0) {
            logf("[BLE] Timing      : link->subs %ums (subscribed=%d)",
                 (unsigned)(nowMs() - linkUpMs), subscribedCount);
        }
        if (subscribedCount == 0) {
            if (pBootIn && pBootIn->canNotify()) {
                if (pBootIn->subscribe(true, notifyCb)) {
                    subscribedCount++;
                    logf("[HID] Fallback      : Subscribed to Boot Keyboard Input (0x2A22, handle=0x%04X)",
                         pBootIn->getHandle());
                }
            }
        }

        /* [D422] 一个可订阅口都没有：多半是复用的属性缓存和键盘实际句柄对不上，
           把 forceFullDiscover 置位，断开让 workerTask 重连一次走全量发现。
           只兜一次，避免无 notify 特征的怪设备反复重连。 */
        if (subscribedCount == 0 && !forceFullDiscover) {
            forceFullDiscover = true;
            /* [D448] 全量发现必须同时作废报告表缓存：否则下一轮 getCharacteristics 拿到新服务表，
               却在 `else if (mapParsed)` 处跳过重读，变成"新表 + 旧 consumerBitmap/旧句柄"混用。 */
            invalidateGattCache("no subscribe point -> full discovery retry");
            logf("[HID] No subscribe point; retry with full discovery");
            pClient->disconnect();
            return false;
        }

        /* [D456] 部分订阅失败：有 canNotify 的 0x2A4D 却没能全部订上（subscribe() 返回的就是
           CCCD 0x2902 的同步写结果），说明复用的属性缓存跟真实句柄对不上。
           这里只置位不动手断开——此刻消费者 bitmap 还在用，就地作废会立刻让媒体键失灵；
           等下一次自然重连时由 connect(addr, forceFullDiscover) 走全量发现。
           用 !needCharDisc 限流：本次本来就是新发现的表，再发现一遍没有意义。 */
        if (!needCharDisc && !forceFullDiscover && subscribedCount > 0 && subscribedCount < notifyCapable) {
            forceFullDiscover = true;
            logf("[HID] Partial subscribe (%d/%d); force full discovery on next link",
                 subscribedCount, notifyCapable);
        }

        /* [D445] 0x2A32 从已发现的列表里挑，不再 getCharacteristic(0x2A32)。
           那个调用会再触发一次 discover-by-uuid：实测这把键盘一个发现 1.8~2.0s，
           加上后面那次写又 1.8s，光"给键盘打一次 LED"就吃掉 3.9s——纯装饰动作，
           不值这个价。 */
        NimBLERemoteCharacteristic* pBootOut = nullptr;
        for (auto* pChr : chars) {
            if (pChr->getUUID().equals(UUID_BOOT_KB_OUTPUT)) { pBootOut = pChr; break; }
        }
        if (pBootOut && (pBootOut->canWrite() || pBootOut->canWriteNoResponse())) {
            pLedOutChar = pBootOut;
        }
        /* D325：0x2A32 没有时，退一步找 0x2A4D 里可写的 Output Report 当 LED 口。
           有的键盘（Keychron 系）要收到一次 LED/输出报告才把 HID 引擎挂到这条链路上，
           否则就是"两端都显示已连接、但一个包都不发"。 */
        if (!pLedOutChar) {
            for (auto* pChr : chars) {
                if (!pChr->getUUID().equals(UUID_HID_REPORT)) continue;
                if (!pChr->canWrite() && !pChr->canWriteNoResponse()) continue;
                pLedOutChar = pChr;
                break;
            }
        }
        if (wantDebug) {
            NimBLEConnInfo endInfo = pClient->getConnInfo();
            logf("[HID] Summary       : Subscribed=%d, BootLedOut(0x2A32)=%s (t=+%lums)",
                 subscribedCount,
                 pLedOutChar ? "found" : "none",
                 (unsigned long)(nowMs() - linkUpMs));
            logf("[BLE] Link After HID: Interval=%.2fms, Latency=%u, Timeout=%ums",
                 endInfo.getConnInterval() * 1.25f,
                 (unsigned)endInfo.getConnLatency(),
                 (unsigned)(endInfo.getConnTimeout() * 10));
        }

        // 5. Disconnect and fail if no characteristics were subscribed
        if (subscribedCount == 0) {
            clearDeferredConnParams();
            NimBLEAddress peerAddr = pClient->getPeerAddress();
            NimBLEAddress idAddr = pClient->getConnInfo().getIdAddress();
            lastError.store(Error::SubscribeFailed, std::memory_order_release);
            pClient->disconnect();
            if (fromPairingScan) {
                NimBLEDevice::deleteBond(peerAddr);
                NimBLEDevice::deleteBond(toBaseAddress(peerAddr));
                NimBLEDevice::deleteBond(idAddr);
                NimBLEDevice::deleteBond(toBaseAddress(idAddr));
                NimBLEDevice::deleteBond(addr);
                NimBLEDevice::deleteBond(toBaseAddress(addr));
            }
            return false;
        }

        // Restore peripheral's preferred power-saving connection parameters now that GATT setup is done
        deferConnParams.store(false, std::memory_order_release);
        /* fork4（D323）：不再"恢复外设要的参数"。外设口径（Keychron 7.5ms/30）
           在 WiFi coex 下扛不住，统一落我们自己的口径：15ms / Latency 0 / 8s
           （[D577] 原 25..40ms，见 early 段的正文说明）；
           若此刻正处于 WiFi 起射频的窗口，直接用更宽的让位口径。 */
        bool guard = radioGuard.load(std::memory_order_acquire);
        uint16_t pMin = guard ? 32 : 6;
        uint16_t pMax = guard ? 48 : 6;
        uint16_t pTout = guard ? 1200 : 800;
        hasDeferredParams.store(false, std::memory_order_release);
        {
            bool updOk = pClient->updateConnParams(pMin, pMax, 0, pTout);
            logf("[BLE] ConnParams    : %s Interval=%.2f..%.2fms, Latency=0, Timeout=%ums -> %s",
                 guard ? "Guard" : "Settled",
                 pMin * 1.25f,
                 pMax * 1.25f,
                 (unsigned)(pTout * 10),
                 updOk ? "Requested" : "FAILED");
        }

        NimBLEAddress idAddr = pClient->getConnInfo().getIdAddress();
        std::string addrStr = addr.toString();
        std::string idAddrStr = idAddr.toString();
        const char* nameToStore = (strcmp(nameSrc, "MAC Fallback") == 0) ? "" : peerName;
        savePeerRecordToNvs(addr, nameToStore);
        if (idAddrStr != "00:00:00:00:00:00" && idAddrStr != addrStr) {
            savePeerRecordToNvs(idAddr, nameToStore);
        }

        strncpy(connectedAddrStr, addrStr.c_str(), sizeof(connectedAddrStr) - 1);
        connectedAddrStr[sizeof(connectedAddrStr) - 1] = '\0';

        /* [D460] 记下"上次实际用过的那把"：下次自动回连时优先等它出现，
           其余已保存的键盘要等 PREF_GRACE_MS 宽限才接手。 */
        {
            strncpy(preferredAddr, connectedAddrStr, sizeof(preferredAddr) - 1);
            preferredAddr[sizeof(preferredAddr) - 1] = '\0';
            altSeenMs.store(0, std::memory_order_release);
            nvs_handle_t h;
            if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) == ESP_OK) {
                nvs_set_str(h, "pref", preferredAddr);
                nvs_commit(h);
                nvs_close(h);
            }
            logf("[BLE] Prefer peer   : \"%s\"", preferredAddr);
        }
        if (idAddrStr != "00:00:00:00:00:00") {
            strncpy(connectedIdAddrStr, idAddrStr.c_str(), sizeof(connectedIdAddrStr) - 1);
            connectedIdAddrStr[sizeof(connectedIdAddrStr) - 1] = '\0';
        } else {
            connectedIdAddrStr[0] = '\0';
        }

        logf("[BLE] Ready         : Connected to \"%s\" [%s]", peerName, connectedAddrStr);
        {
            /* D324：V2.2.323 现场"已连接但按键无反应"，先确认链路是否真的加密了——
               不少 BLE 键盘只在加密链路上才发 Input Report，未加密就静默丢弃。 */
            NimBLEConnInfo info = pClient->getConnInfo();
            logf("[BLE] Security      : encrypted=%d authenticated=%d bonded=%d",
                 info.isEncrypted() ? 1 : 0,
                 info.isAuthenticated() ? 1 : 0,
                 info.isBonded() ? 1 : 0);
        }
        lastError.store(Error::None, std::memory_order_release);
        pairingMode = false;
        everConnected.store(true, std::memory_order_release);   /* [D416] 首次连接达成，密扫窗口回到短档 */
        forceFullDiscover = false;   /* [D422] 这次订阅正常，下次继续用属性缓存 */
        setState(State::Connected);

        /* [D445] LED 打点挪到"已连接"之后：它要等键盘回一次写完成（实测 0.3~1.8s），
           放在前面会让"蓝牙已连接"提示白等这一两秒。写失败无所谓，不影响按键。 */
        if (pLedOutChar) {
            uint8_t leds[1] = {0x00};
            bool wok = pLedOutChar->writeValue(leds, sizeof(leds), true);
            if (wantDebug) {
                logf("[HID] LED Poke      : handle=0x%04X -> %s (after ready, t=+%lums)",
                     pLedOutChar->getHandle(), wok ? "ok" : "FAILED",
                     (unsigned long)(nowMs() - linkUpMs));
            }
        }
        return true;
    }

    void handleNotify(uint16_t handle, uint8_t* pData, size_t length) {
        /* [D570] 每份通知只应 +1。缺字母时先看这个数对不对：它等于"链路到底送进来几份"，
           比日志环更可靠（日志会被刷掉、也会被限流）。 */
        g_rxNotify.fetch_add(1, std::memory_order_relaxed);
        auto cb = rawCallback.load(std::memory_order_acquire);
        if (cb) {
            cb(handle, pData, length);
        }

        if (!eventQueue || !pData) return;
        const bool wantRelease = emitRelease.load(std::memory_order_acquire);

        /* D324 诊断：第二把键盘"显示已连接、按键没反应"要先分清是
           ①根本没收到通知，还是 ②收到了但被长度判定丢掉。只记前 40 条。 */
        {
            static int s_rxDump = 0;
            static uint32_t s_rxTotal = 0;
            s_rxTotal++;
            /* [D459] 除了前 40 条原文，每 20 条留一条计数行：现场核"到底有没有包"时，
               不用赌 40 条窗口有没有被日志环冲掉。 */
            if ((s_rxTotal % 20) == 0) {
                logf("[HID] Rx#%lu        : h=0x%04X len=%u", (unsigned long)s_rxTotal,
                     handle, (unsigned)length);
            }
            if (s_rxDump < 40) {
                s_rxDump++;
                logf("[HID] Rx          : h=0x%04X len=%u %02X %02X %02X %02X %02X %02X",
                     handle, (unsigned)length,
                     length > 0 ? pData[0] : 0, length > 1 ? pData[1] : 0,
                     length > 2 ? pData[2] : 0, length > 3 ? pData[3] : 0,
                     length > 4 ? pData[4] : 0, length > 5 ? pData[5] : 0);
            }
        }

        // Bitmap-encoded Consumer Control report (e.g., Logitech K250 Report ID=5)
        bool isBitmapConsumer = false;
        if (consumerBitmap.byteLen > 0 && consumerBitmap.byteLen <= 4 && length == consumerBitmap.byteLen) {
            if (consumerBitmapHandle != 0) {
                isBitmapConsumer = (handle == consumerBitmapHandle);
            } else if (!consumerBitmap.hasArrayConsumer) {
                isBitmapConsumer = true;
            }
        }
        if (isBitmapConsumer) {
            uint32_t mask = 0;
            for (size_t k = 0; k < length; k++) {
                mask |= static_cast<uint32_t>(pData[k]) << (8 * k);
            }
            if (mask != prevConsumerBitmap) {
                uint32_t prev = prevConsumerBitmap;
                if (wantRelease) {
                    for (size_t bit = 0; bit < consumerBitmap.usageCount && bit < 32; bit++) {
                        uint32_t flag = (1UL << bit);
                        if ((prev & flag) != 0 && (mask & flag) == 0 && consumerBitmap.usages[bit] != 0) {
                            KeyEvent rel = makeConsumerRelease(consumerBitmap.usages[bit]);
                            KB_PUSH(eventQueue, &rel);
                        }
                    }
                }
                for (size_t bit = 0; bit < consumerBitmap.usageCount && bit < 32; bit++) {
                    uint32_t flag = (1UL << bit);
                    if ((prev & flag) == 0 && (mask & flag) != 0 && consumerBitmap.usages[bit] != 0) {
                        KeyEvent ev = decodeConsumer(consumerBitmap.usages[bit]);
                        KB_PUSH(eventQueue, &ev);
                    }
                }
                prevConsumerBitmap = mask;
            }
            return;
        }

        // 2-byte Array-encoded Consumer Control report (Usage Page 0x0C, little-endian 16-bit Usage ID)
        if (length == 2) {
            g_len2.fetch_add(1, std::memory_order_relaxed);   // [D571]
            uint16_t usage = static_cast<uint16_t>(pData[0]) | (static_cast<uint16_t>(pData[1]) << 8);
            if (usage != prevConsumer) {
                if (wantRelease && prevConsumer != 0) {
                    KeyEvent rel = makeConsumerRelease(prevConsumer);
                    KB_PUSH(eventQueue, &rel);
                }
                if (usage != 0) {
                    KeyEvent ev = decodeConsumer(usage);
                    KB_PUSH(eventQueue, &ev);
                }
                prevConsumer = usage;
            }
            return;
        }

        uint8_t modifier = pData[0];
        size_t keyOffset = 0;
        size_t keyCount  = 0;

        if (length == 7) {
            // 7-byte format without reserved byte (e.g., Logitech K250): [Mod, Key1..Key6]
            g_len7.fetch_add(1, std::memory_order_relaxed);   // [D571]
            keyOffset = 1;
            keyCount  = 6;
        } else if (length == 8) {
            // Standard 8-byte format: [Mod, Reserved, Key1..Key6]
            g_len8.fetch_add(1, std::memory_order_relaxed);   // [D571]
            keyOffset = 2;
            keyCount  = 6;
        } else if (length == 11) {
            // 11-byte format (e.g., Buffalo): [Mod, Key1..Key10]
            g_len11.fetch_add(1, std::memory_order_relaxed);  // [D571]
            keyOffset = 1;
            keyCount  = 10;
        } else {
            // Ignore vendor-specific reports (e.g., 19-byte Logitech HID++ on ID=17)
            g_lenBad.fetch_add(1, std::memory_order_relaxed); // [D571]
            return;
        }

        if (keyOffset + keyCount > length) {
            keyCount = length - keyOffset;
        }
        if (keyCount > sizeof(prevKeys)) {
            keyCount = sizeof(prevKeys);
        }

        // Ignore HID ErrorRollOver / error codes (0x01..0x03) so held keys are not falsely released
        for (size_t i = 0; i < keyCount; i++) {
            uint8_t k = pData[keyOffset + i];
            if (k >= 0x01 && k <= 0x03) {
                /* [D571] 整份丢弃是 HID 规范的做法（内容不可信），但代价是这一拍里的
                   所有真键（可能是 h、空格、回车、退格）一起消失，而且多数键盘
                   在快速连打相邻键时会报 ErrorRollOver。先把次数和原文记下来：
                   如果 rollover 次数与现场缺字次数对得上，根因就定了，
                   解决方向是让键盘走 NKRO 报告，而不是继续改解析。 */
                g_rollover.fetch_add(1, std::memory_order_relaxed);
                uint32_t nz = 0;
                for (size_t j = 0; j < keyCount; j++) {
                    if (pData[keyOffset + j] != 0) nz++;
                }
                g_roKeys.fetch_add(nz, std::memory_order_relaxed);
                uint8_t slot = (uint8_t)(g_roTotal & 0x03);
                for (size_t j = 0; j < 8; j++) {
                    g_roRaw[slot][j] = (j < length) ? pData[j] : 0;
                }
                g_roRawLen[slot] = (uint8_t)((length > 8) ? 8 : length);
                g_roTotal++;
                return;
            }
        }

        // 1. Emit key-up events for keys no longer present in the current report
        if (wantRelease) {
            for (size_t j = 0; j < sizeof(prevKeys); j++) {
                uint8_t oldKey = prevKeys[j];
                if (oldKey < 0x04) continue;

                bool stillPressed = false;
                for (size_t i = 0; i < keyCount; i++) {
                    if (pData[keyOffset + i] == oldKey) {
                        stillPressed = true;
                        break;
                    }
                }
                if (!stillPressed) {
                    KeyEvent rel = makeKeyRelease(modifier, oldKey);
                    g_emitUp.fetch_add(1, std::memory_order_relaxed);   // [D570]
                    KB_PUSH(eventQueue, &rel);
                }
            }
        }

        // 2. Emit key-down events for newly added keys
        for (size_t i = 0; i < keyCount; i++) {
            uint8_t key = pData[keyOffset + i];
            if (key < 0x04) continue;

            bool alreadyPressed = false;
            for (size_t j = 0; j < sizeof(prevKeys); j++) {
                if (prevKeys[j] == key) {
                    alreadyPressed = true;
                    break;
                }
            }
            if (!alreadyPressed) {
                if (key == 0x53) {
                    bool nextNum = !numLock.load(std::memory_order_acquire);
                    numLock.store(nextNum, std::memory_order_release);
                    logf("[HID] NumLock       : toggled -> %s", nextNum ? "ON" : "OFF");
                }
                KeyEvent ev = decodeKey(modifier, key);
                g_emitDown.fetch_add(1, std::memory_order_relaxed);   // [D570]
                KB_PUSH(eventQueue, &ev);
            } else {
                g_dupDown.fetch_add(1, std::memory_order_relaxed);    // [D571]
            }
        }

        memset(prevKeys, 0, sizeof(prevKeys));
        memcpy(prevKeys, &pData[keyOffset], keyCount);
    }

    KeyEvent decodeConsumer(uint16_t usage) const {
        return blekbd::internal::decodeConsumer(usage);
    }

    KeyEvent makeConsumerRelease(uint16_t usage) const {
        return blekbd::internal::makeConsumerRelease(usage);
    }

    KeyEvent decodeKey(uint8_t modifier, uint8_t keycode) const {
        return blekbd::internal::decodeKey(
            modifier,
            keycode,
            layout.load(std::memory_order_acquire),
            numLock.load(std::memory_order_acquire));
    }

    KeyEvent makeKeyRelease(uint8_t modifier, uint8_t keycode) const {
        return blekbd::internal::makeKeyRelease(
            modifier,
            keycode,
            layout.load(std::memory_order_acquire),
            numLock.load(std::memory_order_acquire));
    }

    static void workerTask(void* arg) {
        auto* self = static_cast<Impl*>(arg);
        self->enterDefaultStandby();

        while (true) {
            xSemaphoreTake(self->wakeSem, pdMS_TO_TICKS(500));

            // 0. D375：待机静默开关（RadioOff）。关：断链路 + 停扫 + 回 Idle，不再背动扫描；
            //    开：直接回 WaitingReconnect（bonds>0 时头 20s 高占空扫），抓键盘醒来后的广播。
            bool wantOff = self->radioOff.load(std::memory_order_acquire);
            if (wantOff != self->radioOffApplied) {
                self->radioOffApplied = wantOff;
                if (wantOff) {
                    self->logf("[BLE] RadioOff: disconnect + stop scan (standby)");
                    self->hasTarget.store(false, std::memory_order_release);
                    self->pairRequested.store(false, std::memory_order_release);
                    self->stopScan();
                    if (self->pClient && self->pClient->isConnected()) {
                        self->pClient->disconnect();
                        for (int i = 0; i < 30 && self->pClient->isConnected(); i++) {
                            vTaskDelay(pdMS_TO_TICKS(10));
                        }
                    }
                    self->disconnectedFlag.store(false, std::memory_order_release);
                    self->hiDutyActive = false;
                    self->lowDutyActive = false;
                    self->setState(State::Idle);
                } else {
                    self->logf("[BLE] RadioOff cleared: resume reconnect scan");
                    self->enterDefaultStandby();
                }
                self->stateChanged.store(true, std::memory_order_release);
                continue;
            }
            if (wantOff) {
                /* 静默期：只响应"取消静默/解绑"，别的请求一律丢弃，绝不偷偷开扫。 */
                if (self->unpairRequested.exchange(false, std::memory_order_acq_rel)) {
                    /* 解绑：清 bond 后仍然保持静默 */
                    int removed = deleteManagedBonds();
                    clearAllPeerNamesInNvs();
                    self->connectedAddrStr[0] = '\0';
                    self->connectedIdAddrStr[0] = '\0';
                    self->preferredAddr[0] = '\0';          /* [D460] 首选一起清 */
                    self->altSeenMs.store(0, std::memory_order_release);
                    clearPreferredInNvs();
                    /* [D455] 静默期解绑跟常规解绑走同一套收尾：报告表/消费者 bitmap 一起作废。
                       漏这一句的话，解绑后重新配对的另一把键盘会沿用上一把的 bitmap。 */
                    self->invalidateGattCache("unpaired (radio off)");
                    self->logf("[BLE] Unpaired %d bond(s) while radio off", removed);
                }
                self->hasTarget.store(false, std::memory_order_release);
                self->pairRequested.store(false, std::memory_order_release);
                self->cancelPairRequested.store(false, std::memory_order_release);
                continue;
            }

            // 1. Handle unpair all request
            if (self->unpairRequested.exchange(false, std::memory_order_acq_rel)) {
                self->logf("[BLE] Unpairing all saved keyboards...");
                self->stopScan();
                if (self->pClient && self->pClient->isConnected()) {
                    self->pClient->disconnect();
                    for (int i = 0; i < 20 && self->pClient->isConnected(); i++) {
                        vTaskDelay(pdMS_TO_TICKS(10));
                    }
                }
                self->disconnectedFlag.store(false, std::memory_order_release);
                int removed = deleteManagedBonds();
                clearAllPeerNamesInNvs();
                self->logf("[BLE] Unpaired %d managed keyboard bond(s)", removed);
                self->peerName[0] = '\0';
                self->connectedAddrStr[0] = '\0';
                self->connectedIdAddrStr[0] = '\0';
                self->preferredAddr[0] = '\0';          /* [D460] 首选一起清 */
                self->altSeenMs.store(0, std::memory_order_release);
                clearPreferredInNvs();
                self->lastError.store(Error::None, std::memory_order_release);
                /* [D448] 换键盘了：报告表缓存、消费者 bitmap 与句柄一起作废 */
                self->invalidateGattCache("unpaired");
                vTaskDelay(pdMS_TO_TICKS(100));
                self->enterDefaultStandby();
                self->stateChanged.store(true, std::memory_order_release);
                continue;
            }

            // 2. Handle pairing cancel request
            if (self->cancelPairRequested.exchange(false, std::memory_order_acq_rel)) {
                self->logf("[BLE] Pairing canceled by user");
                self->stopScan();
                self->enterDefaultStandby();
                continue;
            }

            // 3. Handle new pairing start request
            if (self->pairRequested.exchange(false, std::memory_order_acq_rel)) {
                uint32_t ms = self->pairingReqTimeoutMs.load(std::memory_order_acquire);
                /* [fork2] 只扫不连（列表用）且 duration=0 = 后台常驻扫描，别立刻超时回 Idle */
                if (self->scanOnly.load(std::memory_order_acquire) && ms == 0) ms = 86400000u;
                self->enterPairingScan(ms);
                continue;
            }

            // 3.5 [D329] 诊断：主动断链路（/bledrop），后续流程与真实掉线一致
            if (self->dropRequested.exchange(false, std::memory_order_acq_rel)) {
                self->logf("[BLE] Drop requested (diag)");
                if (self->pClient && self->pClient->isConnected()) {
                    self->pClient->disconnect();
                } else {
                    self->disconnectedFlag.store(true, std::memory_order_release);
                }
                continue;
            }

            // 3.6 [D448] 上层换键盘：作废 GATT 缓存后继续，等下一次 connect 重新读表
            if (self->cacheInvalidateReq.exchange(false, std::memory_order_acq_rel)) {
                self->invalidateGattCache("peer switch (requested)");
            }

            // 4. Handle disconnection event
            if (self->disconnectedFlag.exchange(false, std::memory_order_acq_rel)) {
                if (self->state.load(std::memory_order_acquire) != State::PairingScan) {
                    self->enterDefaultStandby();
                }
                continue;
            }

            /* [D460] 备选接手：首选（上次用过的那把）在 PREF_GRACE_MS 内没出现，才去连另一把
               已保存的键盘。宽限时间存在的意义——两把都在场时不要"谁先广播连谁"，那正是
               "连着 A、在敲 B、按键全无反应"的来源。 */
            if (!self->preferDefaultOnly &&
                self->state.load(std::memory_order_acquire) == State::WaitingReconnect &&
                !self->hasTarget.load(std::memory_order_acquire)) {
                uint32_t seen = self->altSeenMs.load(std::memory_order_acquire);
                if (seen != 0 && (nowMs() - seen) >= PREF_GRACE_MS) {
                    self->altSeenMs.store(0, std::memory_order_release);
                    self->targetAddress = self->altAddr;
                    strncpy(self->candidateName, self->altName, sizeof(self->candidateName) - 1);
                    self->candidateName[sizeof(self->candidateName) - 1] = '\0';
                    self->candidateRssi = self->altRssi;
                    self->hasTarget.store(true, std::memory_order_release);
                    self->logf("[BLE] Prefer miss   : %.1fs 无首选，改连备选 \"%s\"",
                               (double)PREF_GRACE_MS / 1000.0, self->candidateName);
                }
            }

            // 5. Connect to discovered target device
            if (self->state.load(std::memory_order_acquire) != State::Connected &&
                self->hasTarget.exchange(false, std::memory_order_acq_rel)) {

                NimBLEAddress addr = self->targetAddress;
                bool wasPairing = self->pairingMode;

                /* [D455] 扫描命中换 peer 的兜底：ble_kb.cpp 的 peer_changed 只在
                   request_connect()（用户选设备 / 主循环主动重连）里判，而 WaitingReconnect
                   与 PairingScan 状态是扫描回调直接置 hasTarget 再走到这里，不经过那一层。
                   两把已配对键盘都在广播时，先到的未必是上一次那把——那就会带着上一把的
                   consumerBitmap 去解析。这里按"目标地址 vs 上次连通地址"补一次判定。 */
                {
                    std::string tgt = addr.toString();
                    const bool same = (self->connectedAddrStr[0] && tgt == self->connectedAddrStr) ||
                                      (self->connectedIdAddrStr[0] && tgt == self->connectedIdAddrStr);
                    if (self->mapParsed && !same) {
                        self->invalidateGattCache("scan target is not last peer");
                    }
                }

                if (!self->connectToTarget(addr, wasPairing)) {
                    self->disconnectedFlag.store(false, std::memory_order_release);

                    // Skip retry delay if aborted by cancel, unpair, or a new pairing request
                    if (self->cancelPairRequested.load(std::memory_order_acquire) ||
                        self->unpairRequested.load(std::memory_order_acquire) ||
                        self->pairRequested.load(std::memory_order_acquire)) {
                        continue;
                    }

                    // Resume pairing scan if time remains; otherwise return to default standby
                    TickType_t deadline = self->pairingDeadlineTick.load(std::memory_order_acquire);
                    if (wasPairing && (int32_t)(deadline - xTaskGetTickCount()) > 0) {
                        self->setState(State::PairingScan);
                        vTaskDelay(pdMS_TO_TICKS(1000));
                        NimBLEScan* pScan = NimBLEDevice::getScan();
                        pScan->clearResults();
                        pScan->start(0, false, true);
                    } else {
                        /* [D442] 失败立刻回扫，不再叠 1s 空窗。
                           回连超时已经压到 1.2s，再加 1s 排队等待等于把下一轮按键
                           广播（键盘被按醒只发几百毫秒）也一起错过。 */
                        self->setState(countManagedBonds() > 0 ? State::WaitingReconnect : State::Idle);
                        self->enterDefaultStandby();
                    }
                }
                continue;
            }

            /* [D425] 掉线后不再降档。原来 20s/60s 密扫之后回落到 40%（60/150）长期态，
               理由是把"设备一直醒着"当成常态省电；但设备有自动睡眠，真正省电的出口
               是待机里 ble_kb_radio_off() 把整条射频停掉，醒着这段时间人就在旁边，
               宁可 100% 连续被动扫描（不发射，只有收音）也要保证随手一按就连上。 */

            /* [D411 撤回 D409 5.6] 6% 档（1000/60）实测不通：键盘从睡眠被按醒时只发很短
               一串快广播（几包到十几包，几百 ms 内就停），1s 才开 60ms 窗几乎必然整段错过，
               现象是"设备一直开着时按键盘连不上，必须让设备睡一觉再醒（重新从 20s 密扫开始）
               才连得上"。所以长期态就停在 40%（60/150）：20ms~100ms 间隔的唤醒广播在
               每 150ms 开 60ms 的窗口下基本每个包都有 4 成机会、几十个包内必中。
               省电口径仍成立——相对原来 24h 的 80/100 主动扫描（还带 SCAN_REQ 发射），
               现在是不发射的 40% 被动扫描，占空比减半且没有 TX。 */
#if 0
            if (self->state.load(std::memory_order_acquire) == State::WaitingReconnect &&
                !self->hiDutyActive && !self->lowDutyActive &&
                self->lowDutyStartTick != 0 &&
                (int32_t)(xTaskGetTickCount() - self->lowDutyStartTick) > (int32_t)pdMS_TO_TICKS(60000)) {
                self->lowDutyActive = true;
                NimBLEScan* pScan = NimBLEDevice::getScan();
                if (pScan->isScanning()) pScan->stop();
                pScan->setActiveScan(false);
                pScan->setInterval(1000);
                pScan->setWindow(60);
                pScan->setDuplicateFilter(0);
                pScan->clearResults();
                pScan->start(0, false, true);
                self->logf("[BLE] Reconnect scan: deep-idle 60/1000ms (80s quiet)");
            }
#endif

            // 6. Monitor pairing scan timeout
            if (self->state.load(std::memory_order_acquire) == State::PairingScan) {
                TickType_t deadline = self->pairingDeadlineTick.load(std::memory_order_acquire);
                if ((int32_t)(xTaskGetTickCount() - deadline) >= 0) {
                    self->logf("[BLE] PairingScan timed out");
                    self->stopScan();
                    self->lastError.store(Error::PairingTimeout, std::memory_order_release);
                    self->enterDefaultStandby();
                }
            }
        }
    }
};

// --- Public API Wrapper ---

BleKbdHost::BleKbdHost() : impl_(new Impl()) {}
BleKbdHost::~BleKbdHost() { delete impl_; }

void BleKbdHost::begin(const char* hostName, bool initBleStack) {
    if (impl_->started) return;
    impl_->started = true;

    bool usePasscode = impl_->passcodePairing.load(std::memory_order_acquire);
    if (initBleStack) {
        NimBLEDevice::init(hostName);
        NimBLEDevice::setSecurityAuth(true, usePasscode, true);
        NimBLEDevice::setSecurityIOCap(
            usePasscode ? BLE_HS_IO_DISPLAY_ONLY : BLE_HS_IO_NO_INPUT_OUTPUT);
        NimBLEDevice::setSecurityInitKey(BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID);
        NimBLEDevice::setSecurityRespKey(BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID);
    }

    char storedSig[64];
    char expectedSig[64];
    int purgedBonds = 0;
    if (ensureNvsEnvCompatible(initBleStack,
                               storedSig, sizeof(storedSig),
                               expectedSig, sizeof(expectedSig),
                               purgedBonds)) {
        ESP_LOGI(TAG, "NVS ledger initialized/reset: \"%s\" -> \"%s\" (purged %d bonds)",
                 storedSig[0] ? storedSig : "(none)", expectedSig, purgedBonds);
        impl_->logf("[NVS] Initialized/reset ledger: \"%s\" -> \"%s\" (purged %d bonds)",
                    storedSig[0] ? storedSig : "(none)", expectedSig, purgedBonds);
    } else {
        int managedNow = countManagedBonds();
        ESP_LOGI(TAG, "NVS ledger reused (sig=\"%s\", managedBonds=%d)",
                 expectedSig, managedNow);
        impl_->logf("[NVS] Reused existing ledger (sig=\"%s\", managedBonds=%d)",
                    expectedSig, managedNow);
    }
    
    impl_->logf("[BLE] Host Security : initStack=%d, IO=%s, Bond=1, MITM=%d, SC=1, SavedBonds=%d (Total=%d)",
                initBleStack ? 1 : 0,
                usePasscode ? "DisplayOnly" : "NoInputNoOutput",
                usePasscode ? 1 : 0,
                countManagedBonds(),
                NimBLEDevice::getNumBonds());

    // Pre-create client before workerTask starts so disconnect() is thread-safe during Connecting
    impl_->pClient = NimBLEDevice::createClient();
    impl_->pClient->setClientCallbacks(impl_, false);
    impl_->pClient->setConnectTimeout(6000);

    NimBLEScan* pScan = NimBLEDevice::getScan();
    pScan->setScanCallbacks(impl_, false);

    xTaskCreate(Impl::workerTask, "BleKbTask", 6144, impl_, 1, &impl_->taskHandle);
}

void BleKbdHost::setPasscodePairing(bool enable) {
    impl_->passcodePairing.store(enable, std::memory_order_release);
}

bool BleKbdHost::getPasscodePairing() const {
    return impl_->passcodePairing.load(std::memory_order_acquire);
}

void BleKbdHost::startPairing(uint32_t timeoutMs) {
    impl_->pairingReqTimeoutMs.store(timeoutMs, std::memory_order_release);
    impl_->pairRequested.store(true, std::memory_order_release);
    impl_->abortConnectingIfNeeded();
    impl_->notifyWorker();
}

void BleKbdHost::cancelPairing() {
    impl_->cancelPairRequested.store(true, std::memory_order_release);
    impl_->abortConnectingIfNeeded();
    impl_->notifyWorker();
}

/* ── [fork1] 手工选设备：扫描列表 + 按地址连接 ───────────────────────────── */

void BleKbdHost::setScanResultCallback(ScanResultCallback cb) {
    impl_->scanResultCb.store(cb, std::memory_order_release);
}

void BleKbdHost::startScanOnly(uint32_t durationMs) {
    impl_->scanOnly.store(true, std::memory_order_release);
    impl_->pairingReqTimeoutMs.store(durationMs, std::memory_order_release);
    impl_->pairRequested.store(true, std::memory_order_release);
    impl_->abortConnectingIfNeeded();
    impl_->notifyWorker();
}

void BleKbdHost::stopScanOnly() {
    impl_->scanOnly.store(false, std::memory_order_release);
    impl_->cancelPairRequested.store(true, std::memory_order_release);
    impl_->notifyWorker();
}

void BleKbdHost::connectTo(const char* addr, uint8_t addrType, const char* name) {
    if (!addr) return;
    NimBLEAddress a(std::string(addr), addrType);
    impl_->requestConnect(a, name);
}

bool BleKbdHost::isPeerBondedHere(const char* addr, uint8_t addrType) {
    if (!addr) return false;
    NimBLEAddress a(std::string(addr), addrType);
    return isPeerBonded(a);
}

/* fork4（D323）：WiFi 起射频前叫一次 setRadioGuard(true)，把 BLE 连接口径放宽
   （40..60ms / 12s supervision timeout），扫描 + 换信道 + 关联这几秒就不容易把键盘打掉；
   拿到 IP 或失败后再 setRadioGuard(false) 落回常态 25..40ms / 8s。未连接时只记标志。 */
void BleKbdHost::setRadioGuard(bool on) {
    impl_->radioGuard.store(on, std::memory_order_release);
    if (!impl_->started || !isConnected() || !impl_->pClient) return;
    uint16_t pMin  = on ? 32 : 6;
    uint16_t pMax  = on ? 48 : 6;
    uint16_t pTout = on ? 1200 : 800;
    bool ok = impl_->pClient->updateConnParams(pMin, pMax, 0, pTout);
    impl_->logf("[BLE] RadioGuard    : %s Interval=%.2f..%.2fms, Latency=0, Timeout=%ums -> %s",
                on ? "ON" : "OFF",
                pMin * 1.25f, pMax * 1.25f, (unsigned)(pTout * 10),
                ok ? "Requested" : "FAILED");
}

void BleKbdHost::requestUnpair() {
    impl_->unpairRequested.store(true, std::memory_order_release);
    impl_->abortConnectingIfNeeded();
    impl_->notifyWorker();
}

/* D329：诊断用，主动断开当前链路，后续走与真实掉线完全相同的流程。 */
void BleKbdHost::dropLink() {
    if (!impl_->started) return;
    impl_->dropRequested.store(true, std::memory_order_release);
    impl_->notifyWorker();
}

/* D448：上层换键盘时作废 GATT 缓存（报告表 + 消费者 bitmap + 句柄）。
   只置请求、由 workerTask 落地，避免跨任务改非原子字段。同机重连不要调。 */
void BleKbdHost::invalidateGattCache() {
    if (!impl_) return;
    impl_->cacheInvalidateReq.store(true, std::memory_order_release);
    impl_->notifyWorker();
}

/* D375：待机静默。off=true 断开并彻底停扫（键盘睡着时扫描纯耗电）；off=false 立刻回高占空比回连。 */
void BleKbdHost::setRadioOff(bool off) {
    if (!impl_->started) return;
    impl_->radioOff.store(off, std::memory_order_release);
    impl_->notifyWorker();
}

bool BleKbdHost::isRadioOff() const {
    return impl_->radioOff.load(std::memory_order_acquire);
}

bool BleKbdHost::hasSavedBond() const {
    return impl_->started && countManagedBonds() > 0;
}

int BleKbdHost::getPairedCount() const {
    if (!impl_->started) return 0;
    return countManagedBonds();
}

bool BleKbdHost::getPairedDevice(int index, PairedDevice& outDevice) const {
    memset(&outDevice, 0, sizeof(outDevice));
    if (!impl_->started) return false;

    NimBLEAddress bondAddr{};
    if (!getManagedBondedAddress(index, bondAddr)) return false;

    std::string addrStr = bondAddr.toString();
    strncpy(outDevice.address, addrStr.c_str(), sizeof(outDevice.address) - 1);

    loadPeerNameFromNvs(bondAddr, outDevice.name, sizeof(outDevice.name));
    outDevice.connected = isConnected() &&
        (strcmp(impl_->connectedAddrStr, outDevice.address) == 0 ||
         strcmp(impl_->connectedIdAddrStr, outDevice.address) == 0);
    return true;
}

BleKbdHost::State BleKbdHost::getState() const {
    return impl_->state.load(std::memory_order_acquire);
}

bool BleKbdHost::pollStateChange(State& outState) {
    if (impl_->stateChanged.exchange(false, std::memory_order_acq_rel)) {
        outState = impl_->state.load(std::memory_order_acquire);
        return true;
    }
    return false;
}

bool BleKbdHost::isConnected() const {
    return getState() == State::Connected;
}

uint32_t BleKbdHost::getPairingRemainingSec() const {
    if (getState() != State::PairingScan) return 0;
    TickType_t deadline = impl_->pairingDeadlineTick.load(std::memory_order_acquire);
    int32_t diffTicks = (int32_t)(deadline - xTaskGetTickCount());
    if (diffTicks <= 0) return 0;
    return (uint32_t)((diffTicks * portTICK_PERIOD_MS + 999) / 1000);
}

const char* BleKbdHost::getDeviceName() const {
    return isConnected() ? impl_->peerName : "";
}

BleKbdHost::Error BleKbdHost::getLastError() const {
    return impl_->lastError.load(std::memory_order_acquire);
}

bool BleKbdHost::pollPasscode(uint32_t& outPasscode) {
    if (impl_->passcodePending.exchange(false, std::memory_order_acq_rel)) {
        outPasscode = impl_->activePasscode.load(std::memory_order_acquire);
        return true;
    }
    return false;
}

bool BleKbdHost::getActivePasscode(uint32_t& outPasscode) const {
    if (impl_->passcodeActive.load(std::memory_order_acquire)) {
        outPasscode = impl_->activePasscode.load(std::memory_order_acquire);
        return true;
    }
    return false;
}

bool BleKbdHost::pollEvent(KeyEvent& outEvent) {
    return xQueueReceive(impl_->eventQueue, &outEvent, 0) == pdTRUE;
}

/* [D570] 丢键计数快照。 */
void BleKbdHost::getStats(Stats& out) const {
    out.rxNotify = g_rxNotify.load(std::memory_order_relaxed);
    out.emitDown = g_emitDown.load(std::memory_order_relaxed);
    out.emitUp   = g_emitUp.load(std::memory_order_relaxed);
    out.qDrop    = g_qDrop.load(std::memory_order_relaxed);
    // [D571]
    out.rollover = g_rollover.load(std::memory_order_relaxed);
    out.roKeys   = g_roKeys.load(std::memory_order_relaxed);
    out.dupDown  = g_dupDown.load(std::memory_order_relaxed);
    out.lenBad   = g_lenBad.load(std::memory_order_relaxed);
    out.len2     = g_len2.load(std::memory_order_relaxed);
    out.len7     = g_len7.load(std::memory_order_relaxed);
    out.len8     = g_len8.load(std::memory_order_relaxed);
    out.len11    = g_len11.load(std::memory_order_relaxed);
}

/* [D571] 最近几次 rollover 报告的原文（最多 4 份，旧的在前）。 */
void BleKbdHost::getRolloverRaw(uint8_t out[4][8], uint8_t* lens, uint8_t* count) const {
    uint8_t total = g_roTotal;
    uint8_t n = (total > 4) ? 4 : total;
    uint8_t first = (total > 4) ? (uint8_t)((total - 4) & 0x03) : 0;
    for (uint8_t i = 0; i < n; i++) {
        uint8_t slot = (uint8_t)((first + i) & 0x03);
        for (int j = 0; j < 8; j++) out[i][j] = g_roRaw[slot][j];
        lens[i] = g_roRawLen[slot];
    }
    if (count) *count = n;
}

/* [D577] 实际协商到的连接间隔（ms）。请求值不等于落地值——键盘可以在参数更新里
   回自己的口径，所以"缺字母"这类跟拍数相关的问题必须看这个数再判断。
   用 nimble 的 C 接口直接查连接描述符，不依赖 NimBLE-Arduino 的包装层。
   未连接时返回 0。 */
uint16_t BleKbdHost::getConnItvlMs() const {
    for (uint16_t h = 0; h < 4; h++) {
        struct ble_gap_conn_desc desc;
        if (ble_gap_conn_find(h, &desc) == 0) {
            /* conn_itvl 单位 1.25ms */
            return (uint16_t)((desc.conn_itvl * 125) / 100);
        }
    }
    return 0;
}

char BleKbdHost::readChar() {
    KeyEvent ev;
    while (pollEvent(ev)) {
        if (ev.pressed && ev.ascii != 0) return ev.ascii;
    }
    return 0;
}

void BleKbdHost::setKeyReleaseEvents(bool enable) {
    impl_->emitRelease.store(enable, std::memory_order_release);
}

bool BleKbdHost::getKeyReleaseEvents() const {
    return impl_->emitRelease.load(std::memory_order_acquire);
}

bool BleKbdHost::sendLedReport(uint8_t ledMask) {
    if (!isConnected() || !impl_->pLedOutChar) return false;
    bool needResp = impl_->pLedOutChar->canWrite();
    return impl_->pLedOutChar->writeValue(&ledMask, 1, needResp);
}

void BleKbdHost::setLayout(Layout layout) {
    impl_->layout.store(layout, std::memory_order_release);
}

BleKbdHost::Layout BleKbdHost::getLayout() const {
    return impl_->layout.load(std::memory_order_acquire);
}

void BleKbdHost::setNumLock(bool enable) {
    impl_->numLock.store(enable, std::memory_order_release);
}

bool BleKbdHost::getNumLock() const {
    return impl_->numLock.load(std::memory_order_acquire);
}

void BleKbdHost::setRawReportCallback(RawReportCallback cb) {
    impl_->rawCallback.store(cb, std::memory_order_release);
}

void BleKbdHost::setDebugLogCallback(DebugLogCallback cb) {
    impl_->debugCallback.store(cb, std::memory_order_release);
}