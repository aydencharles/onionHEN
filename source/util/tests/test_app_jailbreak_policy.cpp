#include "test_harness.h"

#include <onion/app_jailbreak_policy.hpp>

static int test_itemzflow_is_whitelisted(void) {
  const onion::AppJailbreakAllowlist allowlist{};
  TEST_ASSERT_TRUE(
      onion::app_jailbreak::is_whitelisted("ITEM00001", allowlist));
  TEST_ASSERT_STREQ("exact",
                    onion::app_jailbreak::whitelist_reason("ITEM00001",
                                                           allowlist));
  return 0;
}

static int test_existing_policy_is_preserved(void) {
  const onion::AppJailbreakAllowlist allowlist{};
  TEST_ASSERT_TRUE(
      onion::app_jailbreak::is_whitelisted("NPXS39041", allowlist));
  TEST_ASSERT_TRUE(
      onion::app_jailbreak::is_whitelisted("PKGI13337", allowlist));
  TEST_ASSERT_TRUE(
      onion::app_jailbreak::is_whitelisted("PKGI12345", allowlist));
  TEST_ASSERT_TRUE(
      onion::app_jailbreak::is_whitelisted("TOOL00001", allowlist));
  TEST_ASSERT_TRUE(
      onion::app_jailbreak::is_whitelisted("LAPY12345", allowlist));
  TEST_ASSERT_TRUE(
      !onion::app_jailbreak::is_whitelisted("CUSA12345", allowlist));
  TEST_ASSERT_STREQ("prefix", onion::app_jailbreak::whitelist_reason(
                                    "LAPY12345", allowlist));
  TEST_ASSERT_STREQ("none",
                    onion::app_jailbreak::whitelist_reason("CUSA12345",
                                                           allowlist));
  /* Prefix matching must not turn into an unanchored substring match. */
  TEST_ASSERT_TRUE(
      !onion::app_jailbreak::is_whitelisted("XLAPY1234", allowlist));
  return 0;
}

static int test_configured_policy_replaces_defaults(void) {
  onion::AppJailbreakAllowlist allowlist{};
  allowlist.exact_title_ids = {};
  allowlist.exact_title_ids[0] = "CUSA12345";
  allowlist.exact_title_id_count = 1;
  allowlist.title_id_prefixes = {};
  allowlist.title_id_prefixes[0] = "ABCD";
  allowlist.title_id_prefix_count = 1;

  TEST_ASSERT_TRUE(
      onion::app_jailbreak::is_whitelisted("CUSA12345", allowlist));
  TEST_ASSERT_TRUE(
      onion::app_jailbreak::is_whitelisted("ABCD00001", allowlist));
  TEST_ASSERT_TRUE(
      !onion::app_jailbreak::is_whitelisted("ITEM00001", allowlist));
  TEST_ASSERT_TRUE(
      !onion::app_jailbreak::is_whitelisted("LAPY12345", allowlist));
  return 0;
}

static int test_settings_sync_preserves_tracking_on_unrelated_reload(void) {
  using onion::app_jailbreak::SettingsSyncAction;
  using onion::app_jailbreak::allowlist_equals;
  using onion::app_jailbreak::decide_settings_sync;

  const onion::AppJailbreakAllowlist defaults{};
  onion::AppJailbreakAllowlist same_copy = defaults;
  TEST_ASSERT_TRUE(allowlist_equals(defaults, same_copy));

  /* Unrelated setting change (e.g. fan/FPS/log) while enabled must NOT wipe
   * active_apps_ or rebuild kqueue. */
  TEST_ASSERT_TRUE(
      decide_settings_sync(true, defaults, true, same_copy) ==
      SettingsSyncAction::None);

  /* Stay disabled -> no-op. */
  TEST_ASSERT_TRUE(
      decide_settings_sync(false, defaults, false, same_copy) ==
      SettingsSyncAction::None);

  /* Turning on -> update in place. */
  TEST_ASSERT_TRUE(
      decide_settings_sync(false, defaults, true, defaults) ==
      SettingsSyncAction::UpdateInPlace);

  /* Turning off -> clear all tracking. */
  TEST_ASSERT_TRUE(
      decide_settings_sync(true, defaults, false, defaults) ==
      SettingsSyncAction::ClearAll);

  /* Allowlist changed while enabled -> update in place (do not wipe still-allowed apps). */
  onion::AppJailbreakAllowlist updated = defaults;
  updated.exact_title_ids[0] = "CUSA99999";
  TEST_ASSERT_TRUE(!allowlist_equals(defaults, updated));
  TEST_ASSERT_TRUE(
      decide_settings_sync(true, defaults, true, updated) ==
      SettingsSyncAction::UpdateInPlace);

  onion::AppJailbreakAllowlist prefix_changed = defaults;
  prefix_changed.title_id_prefixes[0] = "ZZZZ";
  TEST_ASSERT_TRUE(!allowlist_equals(defaults, prefix_changed));
  TEST_ASSERT_TRUE(
      decide_settings_sync(true, defaults, true, prefix_changed) ==
      SettingsSyncAction::UpdateInPlace);
  return 0;
}

extern "C" int test_app_jailbreak_policy_suite(void) {
  int failures = 0;
  failures += onion_test_run("app_jailbreak.itemzflow_whitelisted",
                             test_itemzflow_is_whitelisted);
  failures += onion_test_run("app_jailbreak.existing_policy",
                             test_existing_policy_is_preserved);
  failures += onion_test_run("app_jailbreak.configured_policy",
                             test_configured_policy_replaces_defaults);
  failures += onion_test_run(
      "app_jailbreak.settings_sync_preserves_tracking",
      test_settings_sync_preserves_tracking_on_unrelated_reload);
  return failures;
}
