// In-place programming of the module: the ROM-loader client against a model
// of the ESP8266 ROM (sim.h), and the policy that decides when to program.
#include <unity.h>

#include <cstring>
#include <vector>

#include "../test_wifi_link/sim.h"
#include "netif_esp/controller.h"
#include "netif_esp/rom_loader.h"

using namespace netif_esp;
using sim::Bench;

void setUp() {}
void tearDown() {}

namespace {

const std::uint32_t kOldBuild = 0x0A0A0A0A;
const std::uint32_t kNewBuild = 0x0B0B0B0B;
const std::uint32_t kImageSize = 301234;  // not a multiple of a block or a sector

struct LoaderRig {
  LoaderRig() : loader(bench.host) { bench.host.set_reset(true); }
  Bench bench;
  RomLoader loader;
  void run_to_end(std::uint32_t max_ms = 120000) {
    bench.run_until(
        max_ms, [&](std::uint32_t now) { loader.poll(now); },
        [&] { return !loader.busy(); });
  }
};

}  // namespace

static void test_erase_size_against_the_rom_fault() {
  // The model of the fault: the ROM erases the sectors up to the next 64 KB
  // boundary on top of the count it is asked for. For every start and size,
  // the corrected request must erase all of the image and at most one sector
  // beyond it.
  const std::uint32_t offsets[] = {0x0, 0x1000, 0x7000, 0xF000, 0x10000, 0x3F000};
  for (std::uint32_t offset : offsets) {
    for (std::uint32_t size = 1; size < 0x48000; size += 0x6F1) {
      const std::uint32_t param = rom_erase_size(offset, size);
      TEST_ASSERT_EQUAL_UINT32(0, param % rom::kSectorSize);
      const std::uint32_t first = offset / 4096;
      const std::uint32_t asked = param / 4096;
      std::uint32_t head = 16 - (first % 16);
      if (head > asked) head = asked;
      const std::uint32_t erased = head + asked;
      const std::uint32_t needed = (size + 4095) / 4096;
      TEST_ASSERT_TRUE(erased >= needed);
      TEST_ASSERT_TRUE(erased <= needed + 1);
    }
  }
  // The values Espressif's note and esptool give for a common case.
  TEST_ASSERT_EQUAL_UINT32(0x1000, rom_erase_size(0, 0x1000 + 1));
  TEST_ASSERT_EQUAL_UINT32((80 - 16) * 0x1000, rom_erase_size(0, 80 * 0x1000));
}

static void test_programs_an_image() {
  LoaderRig r;
  const std::vector<std::uint8_t> image = sim::make_image(kImageSize, kNewBuild);
  // Something is in the flash beyond the image: it must survive.
  const std::uint32_t beyond = 0x4B000;
  std::memset(r.bench.module.rom.flash.data() + beyond, 0x5A, 0x1000);
  r.bench.module.install(sim::make_image(8192, kOldBuild));

  MemoryImage src(image.data(), static_cast<std::uint32_t>(image.size()));
  TEST_ASSERT_TRUE(r.loader.start(src, 0, 45000000, r.bench.host_now()));
  TEST_ASSERT_TRUE(r.loader.busy());
  r.run_to_end();

  TEST_ASSERT_TRUE(r.loader.state() == LoaderState::Done);
  TEST_ASSERT_TRUE(r.loader.fault() == LoaderFault::None);
  sim::FakeRom& rom = r.bench.module.rom;
  TEST_ASSERT_EQUAL(1, rom.begins);
  TEST_ASSERT_EQUAL(295, rom.blocks);  // ceil(301234 / 1024)
  TEST_ASSERT_EQUAL_UINT32(295, r.loader.blocks_total());
  TEST_ASSERT_EQUAL_UINT32(1024, rom.block_size);
  TEST_ASSERT_EQUAL_UINT32(0, rom.offset);
  TEST_ASSERT_FALSE(rom.bad_checksum_seen);
  TEST_ASSERT_FALSE(rom.write_twice);
  TEST_ASSERT_EQUAL_MEMORY(image.data(), rom.flash.data(), image.size());
  // The last block is padded with 0xFF up to its end.
  for (std::uint32_t a = kImageSize; a < 295 * 1024; ++a) {
    TEST_ASSERT_EQUAL_HEX8(0xFF, rom.flash[a]);
  }
  // Erased: all of the image, and not the sector at 0x4B000.
  TEST_ASSERT_TRUE(rom.erased_to >= kImageSize);
  TEST_ASSERT_TRUE(rom.erased_to <= beyond);
  TEST_ASSERT_EQUAL_HEX8(0x5A, rom.flash[beyond]);
  TEST_ASSERT_EQUAL_HEX8(0x5A, rom.flash[beyond + 0xFFF]);
  // Left in reset with GPIO0 released, for the caller to start.
  TEST_ASSERT_TRUE(r.bench.host.reset);
  TEST_ASSERT_FALSE(r.bench.host.boot_low);
  // At 115200 baud a 300 KB image takes about half a minute.
  TEST_ASSERT_TRUE(r.bench.real_ms > 25000 && r.bench.real_ms < 45000);
}

static void test_bytes_that_need_escaping() {
  // An image full of the two bytes SLIP has to escape.
  LoaderRig r;
  std::vector<std::uint8_t> image(5000);
  for (std::size_t i = 0; i < image.size(); ++i) image[i] = (i & 1) ? 0xC0 : 0xDB;
  image[0] = rom::kImageMagic;
  MemoryImage src(image.data(), static_cast<std::uint32_t>(image.size()));
  TEST_ASSERT_TRUE(r.loader.start(src, 0, 45000000, r.bench.host_now()));
  r.run_to_end();
  TEST_ASSERT_TRUE(r.loader.state() == LoaderState::Done);
  TEST_ASSERT_EQUAL_MEMORY(image.data(), r.bench.module.rom.flash.data(), image.size());
}

static void test_the_rom_is_not_asked_for_permission_to_send() {
  // GPIO15 is a strap to the ROM, not RTS. Whatever level it has, the
  // programmer sends.
  LoaderRig r;
  r.bench.wire.rts_stuck = true;
  const std::vector<std::uint8_t> image = sim::make_image(20000, kNewBuild);
  MemoryImage src(image.data(), static_cast<std::uint32_t>(image.size()));
  TEST_ASSERT_TRUE(r.loader.start(src, 0, 45000000, r.bench.host_now()));
  r.run_to_end();
  TEST_ASSERT_TRUE(r.loader.state() == LoaderState::Done);
  TEST_ASSERT_EQUAL_MEMORY(image.data(), r.bench.module.rom.flash.data(), image.size());
}

static void test_a_refused_block_is_sent_again() {
  LoaderRig r;
  const std::vector<std::uint8_t> image = sim::make_image(20000, kNewBuild);
  r.bench.module.rom.bad_status_at = 7;
  MemoryImage src(image.data(), static_cast<std::uint32_t>(image.size()));
  TEST_ASSERT_TRUE(r.loader.start(src, 0, 45000000, r.bench.host_now()));
  r.run_to_end();
  TEST_ASSERT_TRUE(r.loader.state() == LoaderState::Done);
  TEST_ASSERT_EQUAL_MEMORY(image.data(), r.bench.module.rom.flash.data(), image.size());
}

static void test_a_block_that_gets_no_answer_fails_the_update() {
  LoaderRig r;
  const std::vector<std::uint8_t> image = sim::make_image(20000, kNewBuild);
  r.bench.module.rom.silent_at = 5;
  MemoryImage src(image.data(), static_cast<std::uint32_t>(image.size()));
  TEST_ASSERT_TRUE(r.loader.start(src, 0, 45000000, r.bench.host_now()));
  r.run_to_end();
  TEST_ASSERT_TRUE(r.loader.state() == LoaderState::Failed);
  TEST_ASSERT_TRUE(r.loader.fault() == LoaderFault::WriteFailed);
  TEST_ASSERT_EQUAL_UINT32(5, r.loader.blocks_done());
  TEST_ASSERT_TRUE(r.bench.host.reset);
  TEST_ASSERT_FALSE(r.bench.host.boot_low);
}

static void test_no_module_fails_in_bounded_time() {
  LoaderRig r;
  r.bench.module.present = false;
  const std::vector<std::uint8_t> image = sim::make_image(20000, kNewBuild);
  MemoryImage src(image.data(), static_cast<std::uint32_t>(image.size()));
  TEST_ASSERT_TRUE(r.loader.start(src, 0, 45000000, r.bench.host_now()));
  r.run_to_end();
  TEST_ASSERT_TRUE(r.loader.state() == LoaderState::Failed);
  TEST_ASSERT_TRUE(r.loader.fault() == LoaderFault::NoSync);
  TEST_ASSERT_TRUE(r.bench.real_ms < 10000);
  TEST_ASSERT_TRUE(r.bench.host.reset);
  TEST_ASSERT_FALSE(r.bench.host.boot_low);
}

static void test_refuses_what_is_not_an_image() {
  LoaderRig r;
  std::vector<std::uint8_t> junk(4096, 0x00);
  MemoryImage not_image(junk.data(), 4096);
  TEST_ASSERT_FALSE(r.loader.start(not_image, 0, 45000000, r.bench.host_now()));
  TEST_ASSERT_TRUE(r.loader.fault() == LoaderFault::BadImage);
  MemoryImage empty(junk.data(), 0);
  TEST_ASSERT_FALSE(r.loader.start(empty, 0, 45000000, r.bench.host_now()));
  // Nothing was sent and the ROM was never entered.
  TEST_ASSERT_EQUAL(0, r.bench.module.rom.syncs);
  TEST_ASSERT_FALSE(r.bench.host.boot_low);
  // Data for another offset need not look like an image, but the offset has
  // to be a sector boundary.
  TEST_ASSERT_FALSE(r.loader.start(not_image, 0x1234, 45000000, r.bench.host_now()));
  TEST_ASSERT_TRUE(r.loader.start(not_image, 0x3000, 45000000, r.bench.host_now()));
  r.run_to_end();
  TEST_ASSERT_TRUE(r.loader.state() == LoaderState::Done);
  TEST_ASSERT_EQUAL_UINT32(0x3000, r.bench.module.rom.offset);
}

namespace {

struct ControllerRig {
  ControllerRig()
      : tx(4096),
        ctl(bench.host, tx.data(), tx.size()),
        image(sim::make_image(kImageSize, kNewBuild)),
        src(image.data(), static_cast<std::uint32_t>(image.size())) {
    cfg.image = &src;
    cfg.image_build = kNewBuild;
  }
  Bench bench;
  std::vector<std::uint8_t> tx;
  Controller ctl;
  std::vector<std::uint8_t> image;
  MemoryImage src;
  ControllerConfig cfg;

  void start() {
    ctl.configure(cfg);
    ctl.begin(bench.host_now());
    ctl.set_wanted(true, bench.host_now());
  }
  void run(std::uint32_t ms) {
    bench.run(ms, [&](std::uint32_t now) { ctl.poll(now); });
  }
  template <typename Pred>
  bool run_until(std::uint32_t max_ms, Pred&& done) {
    return bench.run_until(
        max_ms, [&](std::uint32_t now) { ctl.poll(now); }, done);
  }
  bool up(std::uint32_t max_ms) {
    return run_until(max_ms, [&] { return ctl.link().state() == LinkState::Up; });
  }
};

}  // namespace

static void test_blank_module_is_programmed_once_when_allowed() {
  ControllerRig r;
  r.cfg.auto_update = true;
  r.start();
  // Probing finds nothing, the image is written, the link comes up on it.
  TEST_ASSERT_TRUE(r.up(60000));
  TEST_ASSERT_TRUE(r.ctl.update_state() == UpdateState::Written);
  TEST_ASSERT_EQUAL_HEX32(kNewBuild, r.ctl.link().module().fw_build);
  TEST_ASSERT_FALSE(r.ctl.build_mismatch());
  TEST_ASSERT_TRUE(r.ctl.update_verified());
  TEST_ASSERT_EQUAL(1, r.bench.module.rom.begins);
  TEST_ASSERT_EQUAL_MEMORY(r.image.data(), r.bench.module.rom.flash.data(), r.image.size());
  r.run(60000);
  TEST_ASSERT_EQUAL(1, r.bench.module.rom.begins);
  TEST_ASSERT_TRUE(r.ctl.link().state() == LinkState::Up);
}

static void test_blank_module_is_left_alone_by_default() {
  ControllerRig r;
  r.start();
  r.run(60000);
  TEST_ASSERT_TRUE(r.ctl.link().state() == LinkState::Absent);
  TEST_ASSERT_TRUE(r.ctl.update_state() == UpdateState::None);
  TEST_ASSERT_EQUAL(0, r.bench.module.rom.syncs);
  TEST_ASSERT_EQUAL_HEX8(0xFF, r.bench.module.rom.flash[0]);
}

static void test_older_build_is_replaced_when_allowed() {
  ControllerRig r;
  r.bench.module.install(sim::make_image(8192, kOldBuild));
  r.cfg.auto_update = true;
  r.start();
  TEST_ASSERT_TRUE(r.run_until(120000, [&] {
    return r.ctl.link().state() == LinkState::Up &&
           r.ctl.link().module().fw_build == kNewBuild;
  }));
  TEST_ASSERT_TRUE(r.ctl.update_verified());
  TEST_ASSERT_EQUAL(1, r.bench.module.rom.begins);
}

static void test_older_build_is_reported_not_replaced_by_default() {
  ControllerRig r;
  r.bench.module.install(sim::make_image(8192, kOldBuild));
  r.start();
  TEST_ASSERT_TRUE(r.up(10000));
  r.run(20000);
  TEST_ASSERT_TRUE(r.ctl.build_mismatch());
  TEST_ASSERT_TRUE(r.ctl.update_state() == UpdateState::None);
  TEST_ASSERT_EQUAL(0, r.bench.module.rom.syncs);
  // On request it is replaced, and the link comes back by itself.
  TEST_ASSERT_TRUE(r.ctl.start_update(r.bench.host_now()));
  TEST_ASSERT_FALSE(r.ctl.start_update(r.bench.host_now()));
  TEST_ASSERT_TRUE(r.ctl.update_state() == UpdateState::Running);
  TEST_ASSERT_FALSE(r.ctl.link().carrier());
  TEST_ASSERT_TRUE(r.run_until(120000, [&] { return r.ctl.update_verified(); }));
  TEST_ASSERT_FALSE(r.ctl.build_mismatch());
}

static void test_failed_update_is_not_repeated() {
  ControllerRig r;
  r.cfg.auto_update = true;
  r.bench.module.rom.silent_at = 3;
  r.start();
  TEST_ASSERT_TRUE(r.run_until(60000, [&] { return r.ctl.update_state() == UpdateState::Failed; }));
  // The module holds a part of an image and does not start. The board goes
  // on without WiFi and does not wear the flash by trying again.
  r.run(400000);
  TEST_ASSERT_EQUAL(1, r.bench.module.rom.begins);
  TEST_ASSERT_TRUE(r.ctl.update_state() == UpdateState::Failed);
  TEST_ASSERT_FALSE(r.ctl.link().carrier());
}

static void test_no_module_with_auto_update_stays_cheap() {
  ControllerRig r;
  r.cfg.auto_update = true;
  r.bench.module.present = false;
  r.start();
  r.run(60000);
  TEST_ASSERT_TRUE(r.ctl.update_state() == UpdateState::Failed);
  TEST_ASSERT_TRUE(r.ctl.loader().fault() == LoaderFault::NoSync);
  TEST_ASSERT_TRUE(r.ctl.link().state() == LinkState::Absent ||
                   r.ctl.link().state() == LinkState::Resetting ||
                   r.ctl.link().state() == LinkState::Booting ||
                   r.ctl.link().state() == LinkState::Probing);
}

static void test_unwanted_during_update_stays_off_after() {
  ControllerRig r;
  r.bench.module.install(sim::make_image(8192, kOldBuild));
  r.start();
  TEST_ASSERT_TRUE(r.up(10000));
  TEST_ASSERT_TRUE(r.ctl.start_update(r.bench.host_now()));
  r.run(5000);
  r.ctl.set_wanted(false, r.bench.host_now());  // the cable went back in
  TEST_ASSERT_TRUE(r.run_until(120000, [&] { return r.ctl.update_state() == UpdateState::Written; }));
  r.run(10000);
  TEST_ASSERT_TRUE(r.ctl.link().state() == LinkState::Disabled);
  TEST_ASSERT_TRUE(r.bench.host.reset);
  TEST_ASSERT_EQUAL_HEX32(kNewBuild, r.bench.module.build());
}

// ---- start_check: the module follows the board's firmware ------------------

static bool checked(ControllerRig& r, CheckState want) {
  return r.run_until(200000, [&] { return r.ctl.check_state() != CheckState::Running; }) &&
         r.ctl.check_state() == want;
}

static void idle_start(ControllerRig& r) {
  r.ctl.configure(r.cfg);
  r.ctl.begin(r.bench.host_now());  // not wanted: the cable is in
}

static void test_check_finds_the_right_build() {
  ControllerRig r;
  r.bench.module.install(r.image);
  idle_start(r);
  TEST_ASSERT_TRUE(r.ctl.start_check(r.bench.host_now()));
  TEST_ASSERT_FALSE(r.ctl.start_check(r.bench.host_now()));
  TEST_ASSERT_TRUE(checked(r, CheckState::Matches));
  TEST_ASSERT_EQUAL(0, r.bench.module.rom.syncs);
  // With the cable in, the module goes back into reset.
  r.run(100);
  TEST_ASSERT_TRUE(r.ctl.link().state() == LinkState::Disabled);
  TEST_ASSERT_TRUE(r.bench.host.reset);
}

static void test_check_leaves_the_radio_off() {
  ControllerRig r;
  r.bench.module.install(sim::make_image(8192, kOldBuild));
  idle_start(r);
  r.ctl.start_check(r.bench.host_now());
  TEST_ASSERT_TRUE(checked(r, CheckState::Matches));
  TEST_ASSERT_FALSE(r.bench.module.radio.was_enabled);
  // The cable comes out: now it is for WiFi.
  r.ctl.set_wanted(true, r.bench.host_now());
  TEST_ASSERT_TRUE(r.up(10000));
  r.run(2000);
  TEST_ASSERT_TRUE(r.bench.module.radio.was_enabled);
}

static void test_check_that_ends_with_the_cable_out_switches_the_radio_on() {
  ControllerRig r;
  r.bench.module.install(r.image);
  idle_start(r);
  r.ctl.start_check(r.bench.host_now());
  r.run(20);
  r.ctl.set_wanted(true, r.bench.host_now());
  TEST_ASSERT_TRUE(checked(r, CheckState::Matches));
  r.run(3000);
  TEST_ASSERT_TRUE(r.bench.module.radio.was_enabled);
}

static void test_check_replaces_another_build() {
  ControllerRig r;
  r.bench.module.install(sim::make_image(8192, kOldBuild));
  idle_start(r);
  r.ctl.start_check(r.bench.host_now());
  TEST_ASSERT_TRUE(checked(r, CheckState::Matches));
  TEST_ASSERT_EQUAL_HEX32(kNewBuild, r.bench.module.build());
  TEST_ASSERT_EQUAL(1, r.bench.module.rom.begins);
  r.run(100);
  TEST_ASSERT_TRUE(r.ctl.link().state() == LinkState::Disabled);
}

static void test_check_fills_a_blank_module_while_wifi_is_wanted() {
  ControllerRig r;
  r.start();
  r.ctl.start_check(r.bench.host_now());
  TEST_ASSERT_TRUE(checked(r, CheckState::Matches));
  r.run(5000);
  TEST_ASSERT_TRUE(r.ctl.link().state() == LinkState::Up);
}

static void test_check_without_a_module() {
  ControllerRig r;
  r.bench.module.present = false;
  idle_start(r);
  r.ctl.start_check(r.bench.host_now());
  TEST_ASSERT_TRUE(checked(r, CheckState::Absent));
  r.run(100);
  TEST_ASSERT_TRUE(r.ctl.link().state() == LinkState::Disabled);
}

static void test_check_reports_a_module_that_cannot_be_written() {
  ControllerRig r;
  r.bench.module.install(sim::make_image(8192, kOldBuild));
  r.bench.module.rom.silent_at = 3;
  idle_start(r);
  r.ctl.start_check(r.bench.host_now());
  TEST_ASSERT_TRUE(checked(r, CheckState::Failed));
  r.run(60000);
  TEST_ASSERT_EQUAL(1, r.bench.module.rom.begins);
  // A later version can try again.
  r.bench.module.rom.silent_at = -1;
  TEST_ASSERT_TRUE(r.ctl.start_check(r.bench.host_now()));
  TEST_ASSERT_TRUE(checked(r, CheckState::Matches));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_erase_size_against_the_rom_fault);
  RUN_TEST(test_programs_an_image);
  RUN_TEST(test_bytes_that_need_escaping);
  RUN_TEST(test_the_rom_is_not_asked_for_permission_to_send);
  RUN_TEST(test_a_refused_block_is_sent_again);
  RUN_TEST(test_a_block_that_gets_no_answer_fails_the_update);
  RUN_TEST(test_no_module_fails_in_bounded_time);
  RUN_TEST(test_refuses_what_is_not_an_image);
  RUN_TEST(test_blank_module_is_programmed_once_when_allowed);
  RUN_TEST(test_blank_module_is_left_alone_by_default);
  RUN_TEST(test_older_build_is_replaced_when_allowed);
  RUN_TEST(test_older_build_is_reported_not_replaced_by_default);
  RUN_TEST(test_failed_update_is_not_repeated);
  RUN_TEST(test_no_module_with_auto_update_stays_cheap);
  RUN_TEST(test_unwanted_during_update_stays_off_after);
  RUN_TEST(test_check_finds_the_right_build);
  RUN_TEST(test_check_leaves_the_radio_off);
  RUN_TEST(test_check_that_ends_with_the_cable_out_switches_the_radio_on);
  RUN_TEST(test_check_replaces_another_build);
  RUN_TEST(test_check_fills_a_blank_module_while_wifi_is_wanted);
  RUN_TEST(test_check_without_a_module);
  RUN_TEST(test_check_reports_a_module_that_cannot_be_written);
  return UNITY_END();
}
