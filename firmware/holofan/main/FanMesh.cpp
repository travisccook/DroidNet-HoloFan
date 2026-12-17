#include "FanMesh.h"
#include <atomic>
#include "BodGuard.h"
#include "BrownoutRide.h"
#include <stdio.h>
#include <string.h>
#include "ClipList.h"
#include "ConfigStoreIdf.h"
#include "Console.h"
#include "FanController.h"
#include "FanMcu.h"
#include "FanVersion.h"
#include "LiftCommands.h"
#include "ListMailbox.h"
#include "ListRecord.h"
#include "ListReport.h"
#include "LoudTest.h"
#include "MaintFsm.h"
#include "MaintIdf.h"
#include "MaintStart.h"
#include "McuProto.h"
#include "MeshRadioIdf.h"
#include "NodeConfig.h"
#include "PowerCycleTrigger.h"
#include "SagLog.h"
#include "SagMeter.h"
#include "MaintVolume.h"
#include "TermRecord.h"
#include "TxPower.h"
#include "ValidityGate.h"
#include "WcbNode.h"
#include "WcbPacket.h"
#include "command.h"
#include "esp_attr.h"
#include "esp_now.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

static constexpr uint8_t DEFAULT_ID = 16;
static constexpr const char* DEFAULT_ALIAS = "HoloFan";
static constexpr uint8_t LOCAL_SENDER = 0;          // console "hl" commands: print, never send
static constexpr int CMDS_PER_LOOP = 4;
static constexpr uint32_t LOOP_MS = 5;              // WcbNode::poll() at <= 10 ms (README)
static constexpr uint8_t TERM_LINES_PER_SEC = 20;

static nodecfg::NodeConfig s_cfg;
static wcb::WcbNode        s_node;
static MeshRadioIdf        s_radio;
static bool                s_wifiOk = false;
static bool                s_radioUp = false;
// The mesh identity this boot runs on (id, octets, channel, password).
// #HLZ / "mesh" changes to s_cfg apply after a reboot, so every radio
// restart (maintenance, #HLFY) must use these, as s_node still does.
static nodecfg::NodeConfig s_radioCfg;
static bool                s_nodeBegun = false;
static uint32_t            s_radioRetryMs = 0;
static constexpr uint32_t  RADIO_RETRY_MS = 5000;
static bool                s_maintOk = false;        // STA netif + handlers ready
static maint::MaintFsm     s_maint;
static maint::ValidityGate s_gate;
static maint::PowerCycleTrigger s_cycles;
static uint8_t             s_storedCycles = 0;       // read once at boot
// 0.9.21: a maintenance request before fan uptime 20 s is held until then
// (MaintStart.h); the fan stays on the mesh and answers commands meanwhile.
static fanlogic::MaintDefer s_defer;
static bool                s_deferSaid = false;      // this command already said "starting up"
static bool                s_fromMesh = false;       // the session running was entered by a WCB (set only on entry)
// 0.9.21: a session a WCB started that nobody uses goes back to the mesh
// (fanlogic::maintLeave: no client in 120 s, or no new connection for 10 min).
static uint32_t            s_servingSince = 0;       // the server's start (taken before startServer)
static uint32_t            s_lastBusy = 0;           // the last loop that saw an upload or a request body
static bool                s_serveFailed = false;    // startServer failed: the return is not "no client"
static fanlogic::MaintLeave s_leaveWhy = fanlogic::MaintLeave::NONE;   // this session is ending by itself, and why
// The hold must outlast the power-cycle count's CLEAR write (an NVS write at
// uptime 10 s), with room to spare, so no join runs under it.
static_assert(fanlogic::MAINT_EARLIEST_MS >= maint::PC_CLEAR_AFTER_MS + 5000,
              "the start-up hold must end well after the power-cycle CLEAR");
static QueueHandle_t       s_lines = nullptr;        // console lines from the UART0 reader
static uint8_t             s_termTarget = 0;         // WCB that last sent us a command
static char                s_slot[17] = "?";
static uint32_t            s_dropped = 0;            // actions dropped: MCU queue full
static fanlogic::LoudTest  s_loud;                   // #HLFY bench test (0.9.4)
static std::atomic<uint8_t> s_txDbm{0};              // #HLFO: saved mesh TX power, 0 = the default (0.9.10)
// A #HLFY read-back may take a whole setVolumeChecked plus an MCU-task pass.
static_assert(fanlogic::LOUD_RESULT_MS >= 2 * (fanlogic::ACT_SETTLE_MAX_MS +
                                               fanlogic::VOLUME_READS * (fanlogic::SETTING_TIMEOUT_MS +
                                                                         fanlogic::QUERY_SETTLE_MAX_MS)) + 5000,
              "LOUD_RESULT_MS must cover setVolumeChecked");
// 0.9.22: the clip list the fan plays (ListRecord.h), kept through an ESP
// reset so the list can resume. Defined above s_termRec for the reason given
// there: it lands after the older records, so s_mv, s_rec and s_termRec keep
// the addresses 0.9.21 gave them and the OTA from 0.9.21 still finds them.
// Their addresses also move with IRAM: on the C2 IRAM and DRAM share one RAM,
// and .dram0.data starts where IRAM ends. ESP-IDF keeps FreeRTOS in IRAM, so
// a FreeRTOS function the image did not use before (xQueuePeek: 314 bytes)
// moves every .noinit record. Compare build/holofan.map after any change.
static __NOINIT_ATTR fanlogic::ListRecord s_listRec;
// The one list, shared with the MCU task's runner under FanMcu's status lock.
// Every member starts at zero (.bss); FanMcu attaches it before any task runs.
static fanlogic::ListMailbox s_lists;
static fanlogic::ListReport  s_listHead;            // the ring's oldest line, as last tried
static uint8_t             s_listTries = 0;          // sendTerm tries s_listHead has had
static std::atomic<uint32_t> s_meshFree{0};          // this task's stack high-water mark (bytes), once a second
// 0.9.21: the WCB that last commanded the fan, kept like s_rec, so the next
// boot can tell it "[fan] restarted (rst=N)" without waiting for a command.
// Defined before s_rec and s_mv on purpose: the build lays .noinit out
// last-defined first, so this lands after them, they keep the addresses
// 0.9.20 gave them, and the OTA from 0.9.20 still puts the volume back. A
// new .noinit record goes here too, above this one; check the .noinit
// section in build/holofan.map after any change.
static __NOINIT_ATTR fanlogic::TermRecord s_termRec;
static_assert(fanlogic::TERM_TARGET_MAX == wcb::MAX_ID, "TermRecord targets are node ids");
// The running #HLFY test, kept through a software reset (the brownout
// handler resets in software; the C2 has no RTC memory, .noinit survives).
static __NOINIT_ATTR fanlogic::LoudRecord s_rec;
static char                s_recLine[CON_LINE_MAX + 1];   // a reset report, sent at the first mesh command
// 0.9.12: the volume to put back after maintenance mode (volume 1 meanwhile),
// kept like s_rec through the reboot that ends an OTA.
static __NOINIT_ATTR fanlogic::MaintVolumeRecord s_mv;
static uint8_t             s_restartTo = 0;               // the WCB to tell, 0 = nothing to send
static uint8_t             s_restartTries = 0;            // sendTerm attempts left
static char                s_restartLine[CON_LINE_MAX + 1];
static bool                s_mvDue = false;               // put it back at s_mvAt
static uint32_t            s_mvAt = 0;
constexpr uint32_t MAINT_VOLUME_WAIT_MS = 2000;   // for volume 1 to read back before the Wi-Fi starts
constexpr uint32_t MAINT_VOLUME_BACK_MS = 5000;   // after the return: not under the boot announces
constexpr uint32_t MAINT_VOLUME_BOOT_MS = 8000;   // after a reboot: the MCU handshake and the announces first
static bool                s_recPending = false;

static uint32_t nowMs() { return (uint32_t)(esp_timer_get_time() / 1000); }

static nodecfg::NodeRuntime runtime() {
  nodecfg::NodeRuntime rt;
  wcb::WcbCounters c = s_node.counters();
  rt.fw = HOLOFAN_VERSION;
  rt.slot = s_slot;
  rt.v2 = s_radio.v2();
  rt.meshUp = s_node.started();
  rt.rx = c.rxOk;
  rt.rej = c.rejMac + c.rejSize + c.rejPassword + c.rejSpoof + c.rejTarget;
  rt.crc = c.crcFail;
  rt.dup = c.dupDrop;
  rt.retry = c.retries;
  rt.gaveUp = c.gaveUp;
  return rt;
}

// Query replies are a mesh broadcast; console "hl" prints instead.
static void reply(uint8_t sender, const char* text) {
  if (sender == LOCAL_SENDER) { printf("%s\n", text); return; }   // con() would cut it at CON_LINE_MAX
  if (!s_cfg.replies || !s_node.started()) return;
  s_node.broadcast(text);
}

// --- 0.9.22 clip lists (ClipList.h, ListMailbox.h): the start, the ends the
// mesh task decides, #HLFI and the [list] lines.

fanlogic::ListMailbox& fanMeshLists() { return s_lists; }
fanlogic::ListRecord& fanMeshListRecord() { return s_listRec; }
void fanMeshListEnd(holofan::ListWhy why, bool untakenToo) { s_lists.cancel(why, untakenToo); }
bool fanMeshListBusy() { return s_loud.active() || sagRunning() || s_maint.state() != maint::State::MESH; }
uint32_t fanMeshStackFree() { return s_meshFree.load(); }

// A [list] line straight back to one node (an #HLFI answer, waiting,
// already): RTERM, or printed when the console asked.
static void sendListLine(const fanlogic::ListReport& r, const uint8_t* slots, int nSlots) {
  char line[CON_LINE_MAX + 1];
  if (fanlogic::formatListReport(r, slots, nSlots, line, sizeof(line)) < 0) return;
  if (r.to == LOCAL_SENDER) printf("%s\n", line);
  else s_node.sendTerm(r.to, line);
}

// The report ring's lines, oldest first, each to its list's starter: printed
// on UART0 once (never through con(), so never mirrored a second time), then
// sent as RTERM, up to LIST_REPORT_TRIES tries while sendTerm fails. A line
// for the mesh waits while the node is not started (s_node.suspend() is what
// stops the sending; the maintenance state is never looked at, so maintLoop's
// pump still sends); a line for the console prints whenever. `all` empties
// the ring now; else one try per call. Returns the lines sent on the mesh.
static int pumpListReports(bool all) {
  int sent = 0;
  for (;;) {
    fanlogic::ListReport r;
    uint8_t slots[holofan::LIST_FAN_MAX];
    int nSlots = 0;
    if (!s_lists.peekReport(r, slots, nSlots)) break;
    if (r.to != LOCAL_SENDER && !s_node.started()) break;
    char line[CON_LINE_MAX + 1];
    const bool fits = fanlogic::formatListReport(r, slots, nSlots, line, sizeof(line)) >= 0;   // every kind fits
    if (s_listTries == 0 || memcmp(&r, &s_listHead, sizeof(r)) != 0) {   // not tried yet (a full ring may
      s_listHead = r;                                                      // have dropped the line tried)
      s_listTries = 0;
      if (fits) printf("%s\n", line);
    }
    bool done = !fits || r.to == LOCAL_SENDER;
    if (!done && s_node.sendTerm(r.to, line)) {
      done = true;
      sent++;
    }
    if (done || ++s_listTries >= fanlogic::LIST_REPORT_TRIES) {
      s_lists.popReport();
      s_listTries = 0;
    }
    if (!all) break;
  }
  return sent;
}

// An end the mesh task decides (the end rule, #HLFF, another list): the
// ended line goes out now, behind any line already waiting in the ring.
static void endList(holofan::ListWhy why) {
  if (s_lists.cancel(why)) pumpListReports(true);
}

// #HLFH. The same list again is answered (already, waiting) and changes
// nothing. Another list ends the one before it (that ended goes out first) and
// goes to the MCU task's runner with its generation; a full MCU queue
// refuses it as busy. While the fan is not READY the starter hears waiting.
static void runListStart(const holofan::ListRequest& req, uint8_t sender) {
  const fanlogic::ListPutResult put = s_lists.put(req, sender, nowMs());
  if (put.kind != fanlogic::ListPut::NEW) {
    sendListLine(put.reply, nullptr, 0);
    return;
  }
  pumpListReports(true);
  if (!fanMcuPost(holofan::Cmd(holofan::CmdType::LIST_START, (int)put.gen))) {
    s_lists.refuse(put.gen, holofan::ListRefuse::BUSY);
    pumpListReports(true);
    return;
  }
  if (!fanMcuReady()) sendListLine(put.reply, nullptr, 0);
}

// #HLFI: what the list is doing, to the asker.
static void answerListInfo(uint8_t sender) {
  uint8_t slots[holofan::LIST_FAN_MAX];
  int nSlots = 0;
  const fanlogic::ListReport r = s_lists.answer(nowMs(), sender, slots, nSlots);
  sendListLine(r, slots, nSlots);
}

// 0.9.30: during a brownout hold (BodGuard.h) the radio transmits at
// BOD_HOLD_TX_DBM; s_txRestore is what it goes back to. Every TX power change
// runs in this task (the #HLFJ probe starts only after txCutEnd()).
static bool   s_txCut = false;
static int8_t s_txRestore = 0;
static std::atomic<bool> s_inMaint{false};            // for the brownout report, read by the guard task

static void txCutEnd() {
  if (!s_txCut) return;
  s_txCut = false;
  esp_wifi_set_max_tx_power(s_txRestore);            // fails only with Wi-Fi stopped, which resets it anyway
}

static void bodTxLoop() {
  if (sagRunning() || s_loud.active()) { txCutEnd(); return; }
  bool hold = bodHolding();
  if (!hold) { txCutEnd(); return; }
  if (s_txCut) return;
  int8_t q = 0;
  constexpr int8_t CUT = fanlogic::BOD_HOLD_TX_DBM * 4;
  if (esp_wifi_get_max_tx_power(&q) != ESP_OK || q <= CUT) return;
  if (esp_wifi_set_max_tx_power(CUT) != ESP_OK) return;
  s_txRestore = q;
  s_txCut = true;
}

// Wi-Fi must be started. The radio keeps to steps (2, 5, 7, 8.5, 11, 13, 14,
// 15, 16.5, 18, 20 dBm) and takes the one at or under what is asked. During
// a brownout hold the new power waits for the hold's end.
static void setTxPower(int quarterDbm) {
  if (s_txCut) { s_txRestore = (int8_t)quarterDbm; return; }
  esp_err_t err = esp_wifi_set_max_tx_power((int8_t)quarterDbm);
  if (err != ESP_OK) con("[mesh] TX power %d/4 dBm not set: %s", quarterDbm, esp_err_to_name(err));
}

// On the mesh the fan transmits at the saved #HLFO power (0.9.10): at
// volume 3 its own 20 dBm bursts dip the supply and start ~10 s silences.
static bool radioStart() {
  s_radioRetryMs = nowMs();
  s_radioUp = s_wifiOk && s_radioCfg.password[0] && s_radio.start(s_radioCfg, s_node);
  if (s_radioUp) setTxPower(fanlogic::txPowerQuarterDbm(s_txDbm.load()));
  return s_radioUp;
}

int fanMeshTxDbm() { return fanlogic::txPowerDbm(s_txDbm.load()); }

// #HLFY<r><s> (bench): volume 3 for s seconds with the radio
// on (r=1) or off (r=0), then the old volume (LoudTest.h). Each volume is
// read back before the next step. While the test holds the radio down,
// RTERM lines wait in the console queue (16 lines) and go out after rejoin.
static uint32_t s_loudReq = 0;                       // the checked-volume request awaited
static int      s_loudHoldEnd = -1;                  // cached volume when the hold ended (-1: not yet)
static bool     s_loudNoBod = false;                 // a sag instrument had the brownout reset off during the test
static uint32_t s_loudUnicast = 0;                   // r=2: unicast frames received (each ACKed on air) at RADIO_OFF

static const char* radioName(int mode) { return mode == 1 ? "on" : mode == 2 ? "RECEIVE-ONLY" : "OFF"; }

static void startLoudTest(int param) {
  holofan::Status st;
  fanMcuSnapshot(&st);
  if (st.state != holofan::FanState::READY) { con("[test] refused: MCU not ready"); return; }
  if (s_maint.state() != maint::State::MESH || !s_radioUp) { con("[test] refused: not on the mesh"); return; }
  if (sagProbeRunning()) { con("[test] refused: #HLFJ is sending (TX power changed)"); return; }
  if (!s_loud.start(param, st.volume, nowMs())) { con("[test] refused: a test is running"); return; }
  s_loudHoldEnd = -1;
  s_loudNoBod = sagRunning();
  uint32_t seq = fanlogic::loudRecordValid(s_rec) ? s_rec.seq + 1 : 1;
  s_rec = {};
  s_rec.seq = seq;
  s_rec.param = (uint32_t)param;
  s_rec.phase = (uint8_t)fanlogic::LoudPhase::PRE;
  fanlogic::loudRecordSeal(s_rec);
  con("[test] %lu: volume 3 for %d s with the radio %s, then volume %d", (unsigned long)seq, s_loud.seconds(),
      radioName(s_loud.mode()), s_loud.restoreVolume());
}

// Every loop while a test runs: where it is, for the next boot if this one ends in a reset.
static void recordLoudTest() {
  if (!s_loud.active() && s_loud.phase() != fanlogic::LoudPhase::DONE) return;
  uint8_t ph = (uint8_t)s_loud.phase();
  if (ph == s_rec.phase && !s_loud.active()) return;   // DONE already recorded
  uint32_t now = nowMs();
  s_rec.phase = ph;
  s_rec.testMs = s_loud.testMs(now);
  s_rec.holdMs = s_loud.holdMs(now);
  fanlogic::loudRecordSeal(s_rec);
}

static void loudLoop() {
  using A = fanlogic::LoudTest::Action;
  if (s_loudReq) {
    int got = fanMcuVolumeResult(s_loudReq);
    if (got >= 0) { s_loudReq = 0; s_loud.volumeResult(got, nowMs()); }
  }
  if (s_loud.active() && sagRunning()) s_loudNoBod = true;
  switch (s_loud.poll(nowMs())) {
    case A::VOLUME_UP:
      s_loudReq = fanMcuVolumeChecked(fanlogic::LOUD_VOLUME);
      if (!s_loudReq) {
        con("[test] MCU task not running: test not started");
        s_loud.cancel();
        s_rec.phase = (uint8_t)fanlogic::LoudPhase::DONE;   // nothing changed: nothing to report after a reset
        fanlogic::loudRecordSeal(s_rec);
      }
      break;
    case A::RADIO_OFF:
      s_rec.phase = (uint8_t)fanlogic::LoudPhase::QUIET;   // sealed before the radio goes (a reset in it reads QUIET)
      fanlogic::loudRecordSeal(s_rec);
      s_loudUnicast = MeshRadioIdf::unicastRx();
      s_node.suspend();                              // r=2: the node sends nothing; the radio still receives
      if (s_loud.mode() == 0) {                      // r=0: ESP-NOW and Wi-Fi stopped
        s_radioUp = false;
        if (!s_radio.powerOff()) con("[test] esp_wifi_stop failed: the radio is still on");
      }
      break;
    case A::VOLUME_RESTORE:
      if (s_loudHoldEnd < 0) {                       // a #HLFV or a mute during the hold shows here
        holofan::Status st;
        fanMcuSnapshot(&st);
        s_loudHoldEnd = st.volume;
      }
      s_loudReq = fanMcuVolumeChecked(s_loud.restoreVolume());
      if (!s_loudReq) s_loud.retry(nowMs());
      break;
    case A::RADIO_ON:
      s_rec.phase = (uint8_t)fanlogic::LoudPhase::REJOIN;  // sealed before esp_wifi_start / PHY calibration
      fanlogic::loudRecordSeal(s_rec);
      if (s_loud.mode() == 2) {
        unsigned acked = (unsigned)(MeshRadioIdf::unicastRx() - s_loudUnicast);
        s_node.rejoin();
        if (acked) con("[test] receive-only hold: %u unicast frames reached the fan (each ACKed on air)", acked);
        break;
      }
      if (radioStart()) { s_node.rejoin(); break; }
      con("[test] the radio did not come back: restarting");
      vTaskDelay(pdMS_TO_TICKS(100));
      fanMcuHoldForRestart();
      fanlogic::termRecordSetPlanned(s_termRec);
      esp_restart();
      break;
    case A::REPORT:
      s_loudReq = 0;
      if (s_loudNoBod) con("[test] NOTE: #HLFE/#HLFJ had the brownout reset off: \"no reset\" is no verdict; read the [sag] L7 count");
      if (s_loud.confirmed() && s_loudHoldEnd != fanlogic::LOUD_VOLUME)
        con("[test] HOLD INTERRUPTED: volume %d at the end of the hold (not 3)", s_loudHoldEnd);
      if (!s_loud.confirmed())
        con("[test] STOPPED: the MCU reported volume %d, not 3; volume %d again (read back %d)", s_loud.upReadBack(),
            s_loud.restoreVolume(), s_loud.restoreReadBack());
      else if (s_loud.restoreReadBack() != s_loud.restoreVolume())
        con("[test] volume 3 for %d s with the radio %s: no reset; RESTORE FAILED: MCU reports volume %d", s_loud.seconds(),
            radioName(s_loud.mode()), s_loud.restoreReadBack());
      else
        con("[test] volume 3 for %d s with the radio %s: no reset; volume %d again (read back)", s_loud.seconds(),
            radioName(s_loud.mode()), s_loud.restoreVolume());
      break;
    case A::NONE:
      break;
  }
}

// #HLFJ probe frame: 250 zero bytes to the WCB group MAC (one burst, no ACK,
// no retry; no WCB accepts it: wrong size and magic). Runs on the probe task.
static bool probeSend(const uint8_t* data, size_t len) {
  uint8_t mac[6];
  wcb::groupMac(s_radioCfg.oct2, s_radioCfg.oct3, mac);
  return esp_now_send(mac, data, len) == ESP_OK;
}

static void runFan(const holofan::Cmd& c, uint8_t sender) {
  char out[holofan::REPLY_MAX + 1];
  switch (c.type) {
    case holofan::CmdType::STATUS: {
      holofan::Status s;
      fanMcuSnapshot(&s);
      s_lists.statusField(s.listPos, s.listCount);   // list=<p>/<n>, or list=- (0.9.22)
      if (holofan::formatStatus(s, out, sizeof(out)) > 0) reply(sender, out);
      return;
    }
    case holofan::CmdType::DIAG:
      fanMcuDiag(out, sizeof(out));
      reply(sender, out);
      return;
    case holofan::CmdType::CATALOG_DUMP:
      fanMcuCatalogLine(out, sizeof(out));
      reply(sender, out);
      return;
    case holofan::CmdType::POWER_ON:
    case holofan::CmdType::POWER_OFF:
      return;                                        // the relay is the HoloLifter's (#HLF1/#HLF0 to node 15)
    case holofan::CmdType::LOUD_TEST:
      startLoudTest(c.param);
      return;
    case holofan::CmdType::SAG_METER:
      if (s_maint.state() != maint::State::MESH) { con("[sag] refused: not on the mesh"); return; }
      if (!sagStart(c.param)) { con("[sag] refused: an instrument is running"); return; }
      con("[sag] levels %d-%d for %d s: NO brownout reset until it ends", c.param / 10000, c.param / 1000 % 10,
          c.param % 1000);
      return;
    case holofan::CmdType::BLUETOOTH:
      if (sagRunning()) { con("[fan] refused: no NVS writes while #HLFE/#HLFJ has the brownout reset off"); return; }
      if (!fanMcuPost(c)) {
        con("[fan] busy: Bluetooth %s not applied and not saved; send it again", c.param ? "on" : "off");
        return;
      }
      configstore::saveBluetooth(c.param != 0);
      con("[fan] Bluetooth %s (saved; off is the default since 0.9.9)", c.param ? "ON" : "off");
      return;
    case holofan::CmdType::TX_POWER: {
      if (sagRunning()) { con("[mesh] refused: no NVS writes while #HLFE/#HLFJ has the brownout reset off"); return; }
      if (s_loud.active()) { con("[mesh] refused: #HLFY test running"); return; }
      s_txDbm.store((uint8_t)c.param);
      configstore::saveTxPower((uint8_t)c.param);
      int8_t q = 0;
      if (s_maint.state() != maint::State::MESH || !s_radioUp) {
        con("[mesh] TX power %d dBm%s saved; used from the next mesh start", fanMeshTxDbm(),
            c.param ? "" : " (the default)");
        return;
      }
      setTxPower(fanlogic::txPowerQuarterDbm(c.param));
      if (esp_wifi_get_max_tx_power(&q) != ESP_OK) q = 0;
      con("[mesh] TX power %d dBm%s saved (maintenance always uses %d); the radio is at %d.%02d dBm", fanMeshTxDbm(),
          c.param ? "" : " (the default)", fanlogic::TX_DBM_MAX, q / 4, (q % 4) * 25);
      return;
    }
    case holofan::CmdType::HEARTBEAT:
      s_node.setHeartbeatMs((uint32_t)c.param * 1000u);
      con("[mesh] heartbeat every %lu s (bench, 2-25 s: 10 s again at reboot or #HLFK00)",
          (unsigned long)(s_node.heartbeatMs() / 1000));
      return;
    case holofan::CmdType::TX_PROBE:
      if (s_maint.state() != maint::State::MESH || !s_radioUp || (s_loud.active() && s_loud.radioOff())) {
        con("[probe] refused: the radio is not on the mesh");
        return;
      }
      txCutEnd();                                  // the probe reads the power it puts back
      if (!sagStartProbe(c.param, probeSend)) { con("[probe] refused: an instrument is running"); return; }
      con("[probe] levels %d-%d at %d dBm, %d frames each (~%d s): NO brownout reset until it ends", c.param / 10000,
          c.param / 1000 % 10, c.param % 1000, fanlogic::PROBE_FRAMES,
          (c.param / 1000 % 10 - c.param / 10000 + 1) * fanlogic::PROBE_FRAMES / 10);
      return;
    default:
      if (!fanMcuPost(c)) con("[fan] busy: command dropped (%u total)", (unsigned)++s_dropped);
      return;
  }
}

// The refusals a held request would meet anyway (0.9.21: checked when it is
// made and again when it runs). True: refused, and the line is printed.
static bool maintFixedRefusal() {
  if (!s_maintOk) { con("[maint] refused: Wi-Fi station not available"); return true; }
  if (s_loud.active()) { con("[maint] refused: #HLFY test running"); return true; }
  if (sagRunning()) { con("[maint] refused: #HLFE sag meter running (no brownout reset)"); return true; }
  return false;
}

// True only when maintenance was really entered (the FSM left MESH).
static bool enterMaint(uint8_t profile) {
  if (maintFixedRefusal()) return false;
  bool set = profile >= 1 && profile <= 2 && s_cfg.profile[profile - 1].ssid[0];
  maint::Refusal r = s_maint.request(profile, set, true, nowMs());
  if (r != maint::Refusal::NONE) {
    con("[maint] refused: %s", r == maint::Refusal::BUSY ? "already in maintenance" : "profile not set");
    return false;
  }
  holofan::Status st;
  fanMcuSnapshot(&st);
  s_mvDue = false;                                  // a volume not yet put back stays in s_mv
  if (fanlogic::maintVolumeEnter(s_mv, st.state == holofan::FanState::READY ? st.volume : 0) &&
      !fanMcuPost(holofan::Cmd(holofan::CmdType::VOLUME, fanlogic::MAINT_VOLUME)))
    con("[maint] MCU busy: the volume was not lowered");
  return true;
}

// DroidNet reads this line (and moves its search by the seconds): keep its
// text as it is.
static void sayMaintHeld() {
  con("[maint] starting up: joining profile %u in %lu s", (unsigned)s_defer.heldProfile(),
      (unsigned long)s_defer.dueInS(nowMs()));
  s_deferSaid = true;
}

// Every way into maintenance (0.9.21): #HLZX from the mesh or "hl", the
// console's "mesh maint", three short power cycles (pcycle). Before uptime
// 20 s the request is held and taken in meshTask.
static void requestMaint(uint8_t profile, bool fromMesh, uint8_t sender, bool pcycle) {
  if (maintFixedRefusal()) return;
  if (!s_defer.request(profile, fromMesh, sender, pcycle, nowMs())) {
    sayMaintHeld();
    return;
  }
  if (enterMaint(profile)) s_fromMesh = fromMesh;
}

// A held request, once due. A WCB's request gets the RTERM back first, so a
// refusal now reaches the WCB that asked, not one that talked in between.
static void takeHeldMaint() {
  uint8_t profile, sender;
  bool fromMesh;
  if (!s_defer.take(nowMs(), profile, fromMesh, sender)) return;
  if (fromMesh) {
    s_termTarget = sender;
    fanlogic::termRecordSet(s_termRec, sender);     // a restart in this session is told to it too
  }
  if (enterMaint(profile)) s_fromMesh = fromMesh;
}

// Volume 1 must be in place before the Wi-Fi's full-power bursts start.
static void waitMaintVolume() {
  for (uint32_t t = 0; t < MAINT_VOLUME_WAIT_MS; t += 50) {
    holofan::Status st;
    fanMcuSnapshot(&st);
    if (st.state != holofan::FanState::READY || st.volume == fanlogic::MAINT_VOLUME) return;
    vTaskDelay(pdMS_TO_TICKS(50));
  }
}

// Back on the mesh (or booted after an OTA): put the volume back once the
// burst of announces is over, so the step up does not land under them.
static void maintVolumeLoop() {
  if (!s_mvDue || (int32_t)(nowMs() - s_mvAt) < 0) return;
  if (s_maint.state() != maint::State::MESH) { s_mvDue = false; return; }   // in maintenance again: its return arms this
  holofan::Status st;
  fanMcuSnapshot(&st);
  if (st.state != holofan::FanState::READY) { s_mvAt = nowMs() + 1000; return; }
  fanlogic::MaintVolumeRecord keep = s_mv;
  int v = fanlogic::maintVolumeLeave(s_mv);
  if (v != 0 && !fanMcuPost(holofan::Cmd(holofan::CmdType::VOLUME, v))) {
    s_mv = keep;                                    // the MCU task's queue is full: again shortly
    s_mvAt = nowMs() + 500;
    return;
  }
  s_mvDue = false;
  if (v > 0) con("[maint] volume back to %d", v);
}

// A session a WCB started, serving, that nobody uses: end it (0.9.21). The
// FSM turns done() into RETURN_TO_MESH at the next poll.
static void maintLeaveCheck() {
  if (s_maint.state() != maint::State::SERVING || s_leaveWhy != fanlogic::MaintLeave::NONE) return;
  fanlogic::MaintLeaveIn in;
  in.serving = !s_serveFailed;
  in.fromMesh = s_fromMesh;
  in.uploadActive = maintidf::uploadActive();
  in.requestBusy = maintidf::requestBusy();
  in.opensSinceServe = maintidf::clientOpens();    // before lastOpenMs(): the HTTP task stamps the time first
  in.lastOpen = maintidf::lastOpenMs();
  in.now = nowMs();                                 // last: never before the open it is compared with
  if (in.uploadActive || in.requestBusy) s_lastBusy = in.now;
  in.servingSince = s_servingSince;
  in.lastBusy = s_lastBusy;
  fanlogic::MaintLeave why = fanlogic::maintLeave(in);
  if (why == fanlogic::MaintLeave::NONE) return;
  s_leaveWhy = why;
  s_maint.done();
}

// Maintenance mode (docs/MAINTENANCE_API.md): leave the mesh, join profile p, serve the
// HTTP API, return on done / no IP in 20 s / link down 20 s; 0.9.21: a
// session a WCB started also returns with no client in 120 s, or no new
// connection for 10 min (maintLeaveCheck).
static void maintLoop() {
  // An upload session holds maintenance through link loss.
  switch (s_maint.poll(nowMs(), maintidf::hasIp(), maintidf::uploadActive())) {
    case maint::Action::LEAVE_MESH_AND_JOIN:
      s_leaveWhy = fanlogic::MaintLeave::NONE;
      s_serveFailed = false;
      con("[maint] leaving mesh, joining profile %u (%s)", s_maint.profile(), s_cfg.profile[s_maint.profile() - 1].ssid);
      fanlogic::termRecordSetMaint(s_termRec, true);   // a restart from here on says ", in maintenance"
      // 0.9.22: the only place maintenance ends a clip list (a held or a
      // refused #HLZX leaves it running); its ended line leaves while the
      // radio is up, with time to go before s_radio.stop() deinits ESP-NOW.
      fanMcuListMaintenance();
      if (pumpListReports(true) > 0) vTaskDelay(pdMS_TO_TICKS(50));
      s_node.suspend();
      if (s_radioUp) { s_radio.stop(); s_radioUp = false; }
      waitMaintVolume();
      {
        char host[25];
        nodecfg::hostnameFromAlias(s_cfg.alias, host, sizeof(host));
        maintidf::join(s_cfg.profile[s_maint.profile() - 1], host);
        setTxPower(fanlogic::maintTxQuarterDbm());      // uploads and OTA: all the range the dome's Wi-Fi link has
      }
      break;
    case maint::Action::START_SERVER: {
      s_servingSince = nowMs();                     // startServer zeroes the connection count
      s_lastBusy = s_servingSince;
      if (!maintidf::startServer(s_cfg.alias, HOLOFAN_VERSION)) {
        con("[maint] HTTP server failed to start; returning to mesh");
        s_serveFailed = true;
        s_maint.done();
        break;
      }
      char ip[16], host[25];
      maintidf::ipString(ip, sizeof(ip));
      nodecfg::hostnameFromAlias(s_cfg.alias, host, sizeof(host));
      con("[maint] serving http://%s/ (mDNS %s.local)", ip, host);
      break;
    }
    case maint::Action::RETURN_TO_MESH:
      con("%s", fanlogic::maintReturnLine(s_leaveWhy));   // DroidNet reads "returning to mesh"
      s_leaveWhy = fanlogic::MaintLeave::NONE;
      s_serveFailed = false;
      maintidf::stop();
      fanMcuMaintEnded();                            // 0.9.28: the card reread the session's uploads owe
      if (radioStart()) s_node.rejoin();   // retried from the mesh task's loop if it fails
      fanlogic::termRecordSetMaint(s_termRec, false);
      if (fanlogic::maintVolumeValid(s_mv)) { s_mvDue = true; s_mvAt = nowMs() + MAINT_VOLUME_BACK_MS; }
      break;
    case maint::Action::NONE:
      break;
  }
  if (maintidf::takeDone()) s_maint.done();
  else maintLeaveCheck();
  if (maintidf::takeReboot()) {
    con("[maint] OTA image staged; rebooting");
    vTaskDelay(pdMS_TO_TICKS(300));                 // let the HTTP 200 leave
    fanMcuHoldForRestart();
    fanlogic::termRecordSetPlanned(s_termRec);
    esp_restart();
  }
}

static void runZ(const nodecfg::ZCmd& z, uint8_t sender) {
  bool writes = z.type != nodecfg::ZType::QUERY && z.type != nodecfg::ZType::MAINT;
  if (writes && sagRunning()) { con("[mesh] refused: no NVS writes while #HLFE/#HLFJ has the brownout reset off"); return; }
  switch (nodecfg::applyZ(z, s_cfg)) {
    case nodecfg::ZResult::SAVED:
      if (!configstore::save(s_cfg)) con("[mesh] ERROR save failed");
      break;
    case nodecfg::ZResult::SAVED_REBOOT:
      if (configstore::save(s_cfg)) con("[mesh] saved; applies after reboot");
      else con("[mesh] ERROR save failed");
      break;
    case nodecfg::ZResult::MAINT:
      requestMaint((uint8_t)z.num, sender != LOCAL_SENDER, sender, false);   // "hl #HLZX" is the console's
      break;
    case nodecfg::ZResult::QUERY: {
      char out[200];
      if (nodecfg::formatNodeReply(s_cfg, runtime(), out, sizeof(out)) > 0) reply(sender, out);
      break;
    }
  }
}

// One mesh (or console "hl") line. Unknown commands are silent on the mesh
// (actions never reply) and reported on the console.
// #HLFX<cmd> [args]: one raw line to the MCU (debug). Over the mesh only
// read/playback commands pass (rawMeshLineAllowed: never v, u, w, y, and no
// volume above VOLUME_MAX); the reply is printed with con(), so it reaches
// the sender as an RTERM line. 0.9.22: a line that may change something ends
// the clip list first (why=#HLFX); a query leaves it running.
static bool runRawFromMesh(const char* rest) {
  while (*rest == ' ') rest++;                       // "#HLFX m 1" and "#HLFXm 1" both work
  if (!fanlogic::rawMeshLineAllowed(rest)) { con("[mcu] refused over the mesh: %s", rest); return true; }
  const holofan::ListWhy why = holofan::listEndForRaw(rest);
  if (why != holofan::ListWhy::NONE) endList(why);
  if (!fanMcuRaw(rest)) con("[mcu] busy");
  return true;
}

// Returns whether the line was one of ours (#HLF..., #HLZ...): only those
// make the sender the RTERM target (0.9.7: mesh broadcasts such as the
// HoloLifter's "#HL:STATUS" replies reach popCommand too).
// 0.9.22: the clip list's three commands are read before the rest
// (parseCommand never returns them), and every #HLF action ends the list
// before it runs (the end rule, ClipList.h).
static bool dispatch(uint8_t sender, char* raw) {
  char* line = lift::normalizeLine(raw);
  holofan::ListRequest req;
  if (holofan::parseListStart(line, req)) { runListStart(req, sender); return true; }
  if (holofan::isListStop(line)) { endList(holofan::ListWhy::HLFF); return true; }
  if (holofan::isListInfo(line)) { answerListInfo(sender); return true; }
  if (strncmp(line, "#HLFX", 5) == 0) { runRawFromMesh(line + 5); return true; }
  holofan::Cmd fc;
  nodecfg::ZCmd zc;
  if (holofan::parseCommand(line, fc)) {
    if (holofan::listEnds(fc)) endList(holofan::listEndFor(fc));
    runFan(fc, sender);
    return true;
  }
  if (nodecfg::parseZ(line, zc)) { runZ(zc, sender); return true; }
  if (sender == LOCAL_SENDER) con("#HL:ERROR badcmd (%s)", line);
  return false;
}

static void printHelp() {
  con("HoloFan %s console (UART0 115200):", HOLOFAN_VERSION);
  con("  hl <#HL...>                  run a mesh command locally (e.g. hl #HLFS)");
  con("  mesh                         show mesh config and counters");
  con("  mesh pw <pw> | oct <hh> <hh> | ch <1-11> | q <0-20> | crc on|off");
  con("  mesh id <1-19> | name <alias> | reply on|off");
  con("  mesh ssid <1|2> <name> | pass <1|2> [pass] | clear <1|2> | off | restart");
  con("  mesh maint <1|2>             maintenance mode (Wi-Fi + HTTP OTA) on profile 1|2");
  con("  radio                        ESP-NOW receive diagnostics");
  con("  mcu <cmd> [args]             send one line to the LED/SD MCU, print its raw reply (never v)");
}

static void handleConsole(char* line) {
  if (strncmp(line, "hl ", 3) == 0) { dispatch(LOCAL_SENDER, line + 3); return; }
  if (strcmp(line, "help") == 0 || strcmp(line, "?") == 0) { printHelp(); return; }
  if (strcmp(line, "radio") == 0) {
    char out[256];
    s_radio.formatDiag(out, sizeof(out));
    printf("%s\n", out);                            // longer than one RTERM line
    return;
  }
  if (strncmp(line, "mcu ", 4) == 0) {
    const holofan::ListWhy why = holofan::listEndForRaw(line + 4);   // as the same line from the mesh (0.9.22)
    if (why != holofan::ListWhy::NONE) endList(why);
    if (!fanMcuRaw(line + 4)) con("[mcu] busy");
    return;
  }
  if (strncmp(line, "mesh", 4) != 0 || (line[4] != '\0' && line[4] != ' ')) {
    con("unknown command (help)");
    return;
  }
  nodecfg::UsbCmd u;
  char err[96];
  if (!nodecfg::parseUsb(line, u, err, sizeof(err))) { con("ERROR %s", err); return; }
  switch (u.type) {
    case nodecfg::UsbType::SHOW: {
      static char out[640];                         // mesh task only
      if (nodecfg::formatShow(s_cfg, runtime(), out, sizeof(out)) > 0) printf("%s\n", out);
      return;
    }
    case nodecfg::UsbType::MAINT:
      requestMaint((uint8_t)u.a, false, LOCAL_SENDER, false);
      return;
    case nodecfg::UsbType::RESTART:
      con("restarting...");
      vTaskDelay(pdMS_TO_TICKS(100));
      fanMcuHoldForRestart();
      fanlogic::termRecordSetPlanned(s_termRec);
      esp_restart();
      return;
    default:
      if (sagRunning()) { con("[mesh] refused: no NVS writes while #HLFE/#HLFJ has the brownout reset off"); return; }
      if (nodecfg::applyUsb(u, s_cfg) && configstore::save(s_cfg)) con("OK saved (mesh restart to apply mesh settings)");
      else con("ERROR save failed");
      return;
  }
}

// Mirror queued console lines to the last sender, at most 20 a second.
bool fanMeshCanSend() { return s_termTarget != 0 && (s_node.started() || s_loud.radioDown()); }

static void pumpTerm() {
  static uint32_t windowMs = 0;
  static uint8_t sent = 0;
  char line[CON_LINE_MAX + 1];
  if (s_loud.radioDown()) return;                  // #HLFY radio-off hold: keep the lines for after rejoin
  while (conTakeMirror(line, sizeof(line))) {
    if (s_termTarget == 0 || !s_node.started()) continue;
    uint32_t now = nowMs();
    if (now - windowMs >= 1000) { windowMs = now; sent = 0; }
    if (sent >= TERM_LINES_PER_SEC) continue;
    sent++;
    s_node.sendTerm(s_termTarget, line);
  }
}

static bool meshBegin() {
  if (!s_cfg.password[0]) {
    con("[mesh] OFF: no mesh password set (UART0: mesh pw <password>, then mesh restart)");
    return false;
  }
  if (!s_wifiOk) return false;
  wcb::WcbConfig wc;
  wc.oct2 = s_cfg.oct2;
  wc.oct3 = s_cfg.oct3;
  wc.id = s_cfg.id;
  wc.floorQ = s_cfg.floorQ;
  strncpy(wc.password, s_cfg.password, sizeof(wc.password) - 1);
  wc.checksum = s_cfg.checksum;
  strncpy(wc.identity.devType, s_cfg.alias, sizeof(wc.identity.devType) - 1);
  strncpy(wc.identity.fw, HOLOFAN_VERSION, sizeof(wc.identity.fw) - 1);
  strncpy(wc.identity.hwRev, HOLOFAN_HWREV, sizeof(wc.identity.hwRev) - 1);
  strncpy(wc.identity.caps, HOLOFAN_CAPS, sizeof(wc.identity.caps) - 1);
  if (!radioStart() || !s_node.begin(wc, s_radio)) {
    con("[mesh] start FAILED (see messages above)");
    return false;
  }
  s_nodeBegun = true;
  con("[mesh] node %u \"%s\" on channel %u, replies %s", s_cfg.id, s_cfg.alias, s_cfg.channel,
      s_cfg.replies ? "broadcast" : "off");
  return true;
}

// OTA validity: a new image in PENDING_VERIFY keeps itself only
// if, within 30 s, it has reached the mesh (when configured). The MCU is
// not required (see s_gate.begin()).
static void gateLoop() {
  // "Reached the mesh" = a frame from another node of this mesh was received
  // on the right MAC (WCBs send a heartbeat every ~10 s). A radio that
  // merely initialised proves nothing about the new image.
  if (s_node.started() && s_radio.macOk() && s_node.counters().rxOk > 0) s_gate.meshUp();
  if (fanMcuAnswered()) s_gate.mcuOk();
  switch (s_gate.poll(nowMs())) {
    case maint::Verdict::VALID:
      if (esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) con("[ota] new image marked valid");
      else con("[ota] ERROR: the new image could not be marked valid");
      break;
    case maint::Verdict::INVALID:
      con("[ota] mesh not up within 30 s: rolling back");
      vTaskDelay(pdMS_TO_TICKS(100));
      fanMcuHoldForRestart();
      fanlogic::termRecordSetPlanned(s_termRec);     // the image it rolls back to reads it if 0.9.21 or later
      esp_ota_mark_app_invalid_rollback_and_reboot();
      break;
    case maint::Verdict::NONE:
      break;
  }
}

// Three short power cycles (each 2-10 s on) enter maintenance on profile 1
// (or 2 if 1 is unset) without the mesh: the way in when the mesh link is down.
static void cyclesLoop() {
  // No NVS writes while #HLFE/#HLFJ has the brownout reset off: the count
  // to store waits here (-1: none) and is written once the instrument ends.
  static int pending = -1;
  switch (s_cycles.poll(nowMs(), s_storedCycles)) {
    case maint::PowerCycleTrigger::Action::COUNT:
      pending = s_cycles.newCount();
      con("[maint] power cycle %u of %u (cycle again within 10 s for maintenance)", s_cycles.newCount(), maint::PC_CYCLES);
      break;
    case maint::PowerCycleTrigger::Action::ENTER_MAINT:
      pending = 0;
      con("[maint] %u power cycles: entering maintenance mode", maint::PC_CYCLES);
      requestMaint(s_cfg.profile[0].ssid[0] ? 1 : 2, false, LOCAL_SENDER, true);   // at 2 s: held until 20 s
      break;
    case maint::PowerCycleTrigger::Action::CLEAR:
      pending = 0;
      break;
    case maint::PowerCycleTrigger::Action::NONE:
      break;
  }
  if (pending >= 0 && !sagRunning()) {
    configstore::savePowerCycles((uint8_t)pending);
    pending = -1;
  }
}

static void meshTask(void*) {
  s_cycles.begin(esp_reset_reason() == ESP_RST_POWERON);
  s_storedCycles = configstore::loadPowerCycles();
  const esp_partition_t* run = esp_ota_get_running_partition();
  esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
  bool pending = run && esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY;
  // The MCU is NOT required: in the droid it can be silent for reasons
  // outside this image (seen 2026-10-06), and requiring it would roll back
  // every update, including the one that fixes it. The mesh (which carries
  // the way back into maintenance mode) is what must work.
  s_gate.begin(pending, s_cfg.password[0] != '\0', false, nowMs());
  if (pending) con("[ota] new image: must reach the mesh within 30 s or it rolls back");
  meshBegin();
  uint8_t sender;
  char line[wcb::COMMAND_FIELD + 1];
  char typed[CON_LINE_MAX + 1];
  uint32_t stackAt = nowMs() - 1000;               // the first pass reads the high-water mark
  for (;;) {
    if ((uint32_t)(nowMs() - stackAt) >= 1000) {   // #HLFQ's hwm= (0.9.22)
      stackAt = nowMs();
      s_meshFree.store((uint32_t)uxTaskGetStackHighWaterMark(nullptr));   // bytes: StackType_t is uint8_t
    }
    gateLoop();
    cyclesLoop();
    s_node.poll();
    // 0.9.21: this boot followed a restart; tell the WCB that last commanded
    // the fan once the node is up (s_termTarget stays unset: other lines
    // still wait for a command). Up to 3 tries while sendTerm fails.
    if (s_restartTo && s_node.started()) {
      if (s_node.sendTerm(s_restartTo, s_restartLine) || --s_restartTries == 0) s_restartTo = 0;
    }
    pumpListReports(false);                        // 0.9.22: the clip list's [list] lines, one try a pass
    for (int i = 0; i < CMDS_PER_LOOP && s_maint.state() == maint::State::MESH && s_node.popCommand(sender, line, sizeof(line)); i++) {
      s_deferSaid = false;
      if (!dispatch(sender, line)) continue;      // not ours: neither the RTERM target nor the reset report
      s_termTarget = sender;                       // RTERM goes to whoever talked to us last (lines go out in pumpTerm)
      fanlogic::termRecordSet(s_termRec, sender);  // and is told of the next restart (0.9.21)
      char boot[CON_LINE_MAX + 1];
      if (fanMcuTakeBootLine(boot, sizeof(boot))) con("%s", boot);   // what the MCU said at connect (0.9.8)
      if (fanMcuTakeLatchedUnprompted(boot, sizeof(boot))) con("[mcu] while off the mesh: %s", boot);
      if (s_recPending) {                          // the last boot ended in a reset during #HLFY
        s_recPending = false;
        con("%s", s_recLine);
        s_rec.reported = 1;
        fanlogic::loudRecordSeal(s_rec);
      }
      // 0.9.21: while a request is held, every answered command says so
      // again (DroidNet's ask during the hold included): one lost line must
      // not make an answer from the mesh read as a join that never started.
      if (s_defer.held() && !s_deferSaid) sayMaintHeld();
    }
    if (xQueueReceive(s_lines, typed, 0) == pdTRUE) handleConsole(typed);
    loudLoop();
    recordLoudTest();
    takeHeldMaint();                               // before pumpTerm: a refusal leaves before maintLoop suspends the node
    pumpTerm();
    maintLoop();
    // The radio failed to come back after maintenance: keep trying, or the
    // fan stays off the mesh until its next power cycle.
    if (s_nodeBegun && !s_radioUp && s_maint.state() == maint::State::MESH && !s_loud.active() && !sagRunning() &&
        (uint32_t)(nowMs() - s_radioRetryMs) >= RADIO_RETRY_MS) {
      con("[mesh] radio is down; restarting it");
      if (radioStart()) s_node.rejoin();
    }
    maintVolumeLoop();
    s_inMaint.store(s_maint.state() != maint::State::MESH);
    bodTxLoop();
    vTaskDelay(pdMS_TO_TICKS(LOOP_MS));
  }
}

void fanMeshStart() {
  if (fanlogic::loudRecordValid(s_rec) && !s_rec.reported && s_rec.phase != (uint8_t)fanlogic::LoudPhase::DONE &&
      s_rec.phase != (uint8_t)fanlogic::LoudPhase::IDLE &&
      fanlogic::loudRecordFormat(s_rec, (int)esp_reset_reason(), s_recLine, sizeof(s_recLine)) > 0) {
    s_recPending = true;
    printf("%s\n", s_recLine);
  }
  // A power-on: .noinit holds whatever was there, and the MCU has started
  // afresh anyway. Any other reset (the reboot of an OTA, a brownout in
  // maintenance): the MCU still plays at the maintenance volume.
  if (esp_reset_reason() == ESP_RST_POWERON) fanlogic::maintVolumeClear(s_mv);
  else if (fanlogic::maintVolumeValid(s_mv)) { s_mvDue = true; s_mvAt = nowMs() + MAINT_VOLUME_BOOT_MS; }
  // 0.9.21: not cleared on a power-on, unlike s_mv: magic and CRC reject what
  // a real power-up leaves in RAM, and an ESP-only power-on reset (rst=1, a
  // deep supply dip) is a restart worth reporting.
  if (fanlogic::restartReport(s_termRec, (int)esp_reset_reason(), s_restartLine, sizeof(s_restartLine)) > 0) {
    printf("%s\n", s_restartLine);
    s_restartTo = s_termRec.target;
    s_restartTries = 3;
  }
  const esp_partition_t* run = esp_ota_get_running_partition();
  if (run) strncpy(s_slot, run->label, sizeof(s_slot) - 1);
  configstore::load(s_cfg, DEFAULT_ID, DEFAULT_ALIAS);
  s_radioCfg = s_cfg;
  s_txDbm.store(configstore::loadTxPower());
  s_lines = xQueueCreate(4, CON_LINE_MAX + 1);
  // The saved Bluetooth choice (#HLFA, off when never saved), applied once by
  // the MCU task after its handshake: no off/on blip at boot when it is on.
  fanMcuPost(holofan::Cmd(holofan::CmdType::BLUETOOTH, configstore::loadBluetooth() ? 1 : 0));
  // 0.9.30: the brownout guard's report goes out like any [fan] line (to the
  // WCB that last commanded the fan); a restart it decides says why at the
  // next boot ("[fan] restarted (rst=9), brownout too long").
  BodHooks hooks;
  hooks.canReport = fanMeshCanSend;
  hooks.report = [](const char* line) { con("%s", line); };
  hooks.inMaint = []() { return s_inMaint.load(); };
  hooks.beforeRestart = [](uint8_t why) {
    fanMcuHoldForRestart();
    fanlogic::termRecordSetBrownout(s_termRec, why);
  };
  bodSetHooks(hooks);
  s_wifiOk = MeshRadioIdf::initWifi();
  s_maintOk = s_wifiOk && maintidf::init();
  xTaskCreate(meshTask, "mesh", 4608, nullptr, 6, nullptr);   // 0.9.18: was 6144; bench 2026-11-13: 2.5 KB used at most
}

void fanMeshConsoleLine(const char* line) {
  char buf[CON_LINE_MAX + 1];
  strncpy(buf, line, sizeof(buf) - 1);
  buf[sizeof(buf) - 1] = '\0';
  if (s_lines && xQueueSend(s_lines, buf, 0) != pdTRUE) printf("console busy: line dropped\n");
}
