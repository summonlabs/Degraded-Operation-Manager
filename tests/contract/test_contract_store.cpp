// Degraded Operation Manager - what the README says about recovery.
#include <algorithm>
#include <string>

#include "contract_common.hpp"

using namespace contract;

namespace {

[[nodiscard]] std::filesystem::path Native(const std::string& utf8) {
  return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
}

[[nodiscard]] std::string Read(const std::filesystem::path& path) {
  std::ifstream stream(path, std::ios::binary);
  std::ostringstream content;
  content << stream.rdbuf();
  return content.str();
}

void Write(const std::filesystem::path& path, const std::string& bytes) {
  std::ofstream stream(path, std::ios::binary | std::ios::trunc);
  stream << bytes;
}

[[nodiscard]] std::filesystem::path Journal(const Facility& facility) {
  return Native(facility.directory.path()) / "journal.domj";
}

/// Closes the store after one decision and hands out the published sequence.
[[nodiscard]] StateSequence Settled(Facility& facility) {
  facility.Open();
  const StateSequence sequence = facility.Evaluate(1000, 3, 400).state_sequence;
  facility.coordinator.reset();
  return sequence;
}

[[nodiscard]] RecoveryReport Recovered(const Facility& facility) {
  StoreOptions options;
  options.directory = facility.directory.path();
  return Must(StateStore::Open(options), "open the store")->recovery();
}

}  // namespace

DOM_TEST(a_journal_whose_creation_was_interrupted_does_not_close_the_store) {
  Facility facility("empty-journal");
  Write(Journal(facility), "");
  facility.Open();
  facility.Evaluate(1000, 3, 400);
  facility.Open();
  DOM_CHECK_EQ(Must(facility.coordinator->GetStatus(), "status").posture, Posture::Restricted);
}

DOM_TEST(a_journal_that_ends_in_zeros_is_torn) {
  Facility facility("zero-tail");
  const StateSequence sequence = Settled(facility);
  Write(Journal(facility), Read(Journal(facility)) + std::string(200, '\0'));
  DOM_CHECK_EQ(Recovered(facility).loaded_sequence, sequence);
  DOM_CHECK_EQ(Recovered(facility).outcome, RecoveryOutcome::Loaded);
}

DOM_TEST(a_last_journal_record_that_was_half_written_is_torn) {
  Facility facility("half-record");
  const StateSequence sequence = Settled(facility);
  std::string journal = Read(Journal(facility));
  std::fill(journal.end() - 40, journal.end(), '\0');
  Write(Journal(facility), journal);
  // The lost record was the commit marker, which recovery writes again.
  const RecoveryReport report = Recovered(facility);
  DOM_CHECK_EQ(report.loaded_sequence, sequence);
  DOM_CHECK_EQ(report.outcome, RecoveryOutcome::RepairedCommitMarker);
}

DOM_TEST(damage_inside_the_journal_is_still_refused) {
  Facility facility("damaged-journal");
  static_cast<void>(Settled(facility));
  std::string journal = Read(Journal(facility));
  journal[40] = static_cast<char>(journal[40] ^ 1);
  Write(Journal(facility), journal);
  StoreOptions options;
  options.directory = facility.directory.path();
  DOM_CHECK_ERR(StateStore::Open(options), ErrorCode::Corrupt);
}

DOM_TEST(an_unpublished_intent_is_reported_once) {
  Facility facility("one-report");
  static_cast<void>(Settled(facility));
  // The intent of the newest generation, whose snapshot never appeared: its
  // publication is taken back together with the commit marker.
  std::string journal = Read(Journal(facility));
  std::string staged = Read(Native(facility.directory.path()) / "snapshot-00000000000000000002.doms");
  DOM_CHECK(!staged.empty());
  std::filesystem::remove(Native(facility.directory.path()) / "snapshot-00000000000000000002.doms");
  const std::size_t marker = 77 + std::string("publish observed").size();
  Write(Journal(facility), journal.substr(0, journal.size() - marker));
  DOM_CHECK_EQ(Recovered(facility).outcome, RecoveryOutcome::DiscardedUnpublished);
  const std::uintmax_t length = std::filesystem::file_size(Journal(facility));
  const RecoveryReport second = Recovered(facility);
  DOM_CHECK_EQ(second.outcome, RecoveryOutcome::Loaded);
  DOM_CHECK_EQ(second.discarded_unpublished, 0u);
  DOM_CHECK_EQ(std::filesystem::file_size(Journal(facility)), length);
}

DOM_TEST(an_open_that_must_not_create_makes_no_store) {
  Facility facility("no-create");
  StoreOptions options;
  options.directory = facility.directory.path();
  options.create_if_missing = false;
  DOM_CHECK_ERR(StateStore::Open(options), ErrorCode::NotFound);
  DOM_CHECK(std::filesystem::is_empty(Native(facility.directory.path())));
  static_cast<void>(Settled(facility));
  DOM_CHECK_OK(StateStore::Open(options));
}

DOM_TEST(a_store_stays_in_its_directory_when_the_current_one_changes) {
  Facility facility("current-directory");
  const std::filesystem::path before = std::filesystem::current_path();
  const std::filesystem::path root = Native(facility.directory.path());
  std::filesystem::create_directory(root / "elsewhere");
  std::filesystem::current_path(root);
  CoordinatorOptions options = dom::test::MakeCoordinatorOptions("store", facility.policy);
  auto opened = Coordinator::Open(options);
  std::filesystem::current_path(root / "elsewhere");
  bool decided = false;
  if (opened) {
    facility.coordinator = std::move(opened.value());
    decided = facility.coordinator->Evaluate(facility.Evaluation(1000, 3, 400)).has_value();
    facility.coordinator.reset();
  }
  std::filesystem::current_path(before);
  DOM_CHECK(decided);
  DOM_CHECK(std::filesystem::exists(root / "store" / "snapshot-00000000000000000002.doms"));
  DOM_CHECK(std::filesystem::is_empty(root / "elsewhere"));
}

DOM_TEST(a_store_directory_may_be_written_in_any_way) {
  Facility facility("spelling");
  static_cast<void>(Settled(facility));
  const std::string path = facility.directory.path();
  for (const std::string& spelled : {path + "/.", path + "\\", path + "\\..\\" + std::filesystem::path(path).filename().string()}) {
    StoreOptions options;
    options.directory = spelled;
    options.create_if_missing = false;
    DOM_CHECK_OK(StateStore::Open(options));
  }
}
