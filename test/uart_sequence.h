#pragma once

#include <cassert>
#include <cstdlib>
#include <deque>
#include <vector>
#include "esphome/components/aux_ac/aux_ac.h"

namespace aux_ac_test {
using namespace esphome;
using Bytes = std::vector<uint8_t>;

enum class Traffic { NORMAL, PING_BEFORE_WRITE, REPORT_BEFORE_STATUS, REPORT_BEFORE_ACK, REPORT_WITHOUT_ACK };

class Bus : public uart::UARTComponent {
 public:
  Traffic traffic = Traffic::NORMAL;
  unsigned writes = 0;
  unsigned small_reads = 0;
  unsigned pongs = 0;
  Bytes status = Bytes(15, 0);

  void receive(uint8_t type, const Bytes &body) {
    Bytes frame{0xBB, 0, type, 0, 0, 0, static_cast<uint8_t>(body.size()), 0};
    frame.insert(frame.end(), body.begin(), body.end());
    uint32_t sum = 0;
    for (size_t i = 0; i < frame.size(); ++i)
      sum += i % 2 == 0 ? frame[i] << 8 : frame[i];
    uint16_t checksum = ~((sum >> 16) + (sum & 0xffff));
    frame.push_back(checksum >> 8);
    frame.push_back(checksum & 0xff);
    rx_.insert(rx_.end(), frame.begin(), frame.end());
  }

  void report(uint8_t command, uint8_t temperature) {
    Bytes body(25, 0);
    body[0] = 1;
    body[1] = command;
    body[7] = 0x20 + temperature;
    receive(AC_PTYPE_INFO, body);
  }

  void write_array(const uint8_t *data, size_t len) override {
    if (data[2] == AC_PTYPE_PING) {
      const Bytes pong{0xBB, 0, 1, 0x80, 1, 0, 8, 0, 0x1C, 0x27, 0, 0, 0, 0, 0, 0, 0x1E, 0x58};
      assert(Bytes(data, data + len) == pong);
      ++pongs;
      return;
    }
    assert(data[2] == AC_PTYPE_CMD);
    switch (data[AC_HEADER_SIZE]) {
      case AC_CMD_STATUS_SMALL:
        ++small_reads;
        if (traffic == Traffic::REPORT_BEFORE_STATUS)
          report(AC_CMD_STATUS_PERIODIC, 24);
        status[0] = 1;
        status[1] = AC_CMD_STATUS_SMALL;
        receive(AC_PTYPE_INFO, status);
        if (traffic == Traffic::PING_BEFORE_WRITE && writes == 0)
          receive(AC_PTYPE_PING, {});
        break;
      case AC_CMD_STATUS_BIG:
        report(AC_CMD_STATUS_BIG, 20);
        break;
      case AC_CMD_SET_PARAMS:
        ++writes;
        status.assign(data + AC_HEADER_SIZE, data + len - 2);
        if (traffic == Traffic::REPORT_BEFORE_ACK || traffic == Traffic::REPORT_WITHOUT_ACK)
          report(AC_CMD_STATUS_PERIODIC, 24);
        if (traffic != Traffic::REPORT_WITHOUT_ACK)
          receive(AC_PTYPE_INFO, {1, AC_CMD_SET_PARAMS, data[len - 2], data[len - 1]});
        break;
      default:
        std::abort();
    }
  }

  bool peek_byte(uint8_t *value) override {
    if (rx_.empty()) return false;
    *value = rx_.front();
    return true;
  }
  bool read_array(uint8_t *data, size_t len) override {
    if (len > rx_.size()) return false;
    while (len--) {
      *data++ = rx_.front();
      rx_.pop_front();
    }
    return true;
  }
  size_t available() override { return rx_.size(); }
  uart::UARTFlushResult flush() override { return uart::UARTFlushResult::UART_FLUSH_RESULT_SUCCESS; }
  void check_logger_conflict() override {}

 private:
  std::deque<uint8_t> rx_;
};

inline void pump(aux_ac::AirCon &ac) {
  // Give the component enough loop iterations to drain all queued frames without advancing a timeout.
  for (unsigned i = 0; i < 100; ++i) ac.loop();
}

inline void run(aux_ac::AirCon &ac) {
  for (auto traffic : {Traffic::NORMAL, Traffic::PING_BEFORE_WRITE, Traffic::REPORT_BEFORE_STATUS,
                       Traffic::REPORT_BEFORE_ACK, Traffic::REPORT_WITHOUT_ACK}) {
    Bus bus;
    ac.initAC(&bus);
    bus.status[2] = (24 - 8) << 3;
    bus.status[5] = aux_ac::AC_FANSPEED_AUTO;
    bus.receive(AC_PTYPE_PING, {});
    pump(ac);
    assert(bus.pongs == 1 && bus.small_reads == 1 && !ac.hasSequence());

    bus.traffic = traffic;
    auto call = ac.make_call();
    call.set_mode(climate::CLIMATE_MODE_COOL);
    call.set_target_temperature(25.5f);
    call.perform();
    pump(ac);
    assert(bus.writes == 1);
    assert(bus.pongs == (traffic == Traffic::PING_BEFORE_WRITE ? 2 : 1));
    if (traffic == Traffic::REPORT_WITHOUT_ACK) {
      assert(ac.hasSequence() && bus.small_reads == 2);
      delay(AC_SEQUENCE_DEFAULT_TIMEOUT + 10);
      pump(ac);
      assert(!ac.hasSequence() && bus.small_reads == 2 && bus.writes == 1);
    } else {
      assert(!ac.hasSequence() && bus.small_reads == 3);
      assert(ac.mode == climate::CLIMATE_MODE_COOL && ac.target_temperature == 25.5f);
    }
    if (traffic == Traffic::REPORT_BEFORE_STATUS || traffic == Traffic::REPORT_BEFORE_ACK ||
        traffic == Traffic::REPORT_WITHOUT_ACK)
      assert(ac.current_temperature == 24);
  }
  std::exit(EXIT_SUCCESS);
}
}  // namespace aux_ac_test
