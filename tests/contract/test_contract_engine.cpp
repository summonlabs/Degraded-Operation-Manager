// Degraded Operation Manager - what the README says about criteria and postures.
#include <algorithm>
#include <string>

#include "contract_common.hpp"

using namespace contract;

namespace {

/// Evidence with one record for each value, all of one class and metric.
[[nodiscard]] EvidenceSnapshot Values(EvidenceClass cls, const std::string& metric, Unit unit,
                                      const std::vector<std::int64_t>& values) {
  std::vector<EvidenceRecord> records;
  for (std::size_t i = 0; i < values.size(); ++i) {
    EvidenceRecord record;
    record.cls = cls;
    record.subject = "subject-" + std::to_string(i);
    record.metric = metric;
    record.value = Scalar(unit, values[i]);
    record.observed_at_ms = Instant::FromValue(1000);
    record.generation = Generation::FromValue(1);
    record.producer = "observer";
    records.push_back(std::move(record));
  }
  return Must(EvidenceSnapshot::Build(std::move(records), EvidenceRevision::FromValue(1)), "evidence");
}

[[nodiscard]] PredicateOutcome Decide(const EvidenceSnapshot& evidence, Aggregation aggregation,
                                      Comparator comparator, Scalar threshold) {
  Predicate predicate;
  predicate.cls = evidence.records().front().cls;
  predicate.metric = evidence.records().front().metric;
  predicate.aggregation = aggregation;
  predicate.comparator = comparator;
  predicate.threshold = threshold;
  const EvidenceView view(evidence, Instant::FromValue(1000), Duration::FromValue(30000), {});
  return EvaluatePredicate(predicate, view);
}

[[nodiscard]] PolicyDocument WithLatchedRestricted() {
  PolicyDocument policy = dom::test::MakePolicy();
  for (ModeDefinition& mode : policy.modes) {
    if (mode.cls == OperatingClass::Restricted) {
      mode.latch = LatchMode::UntilExplicitClear;
    }
  }
  return policy;
}

}  // namespace

DOM_TEST(the_maximum_is_the_largest_record_in_any_order) {
  std::vector<std::int64_t> severities = {0, 1, 3};
  do {
    const EvidenceSnapshot evidence =
        Values(EvidenceClass::Incident, "severity", Unit::Code, severities);
    DOM_CHECK(Decide(evidence, Aggregation::Maximum, Comparator::AtLeast, Scalar::Code(3)).satisfied);
    DOM_CHECK(Decide(evidence, Aggregation::Maximum, Comparator::Equals, Scalar::Code(3)).satisfied);
    DOM_CHECK(!Decide(evidence, Aggregation::Maximum, Comparator::AtMost, Scalar::Code(2)).satisfied);
  } while (std::next_permutation(severities.begin(), severities.end()));
}

DOM_TEST(the_minimum_is_the_smallest_record_in_any_order) {
  std::vector<std::int64_t> ratios = {500, 750, 1000};
  const auto ratio = [](std::int64_t value) { return Scalar(Unit::MilliRatio, value); };
  do {
    const EvidenceSnapshot evidence =
        Values(EvidenceClass::Redundancy, "ratio", Unit::MilliRatio, ratios);
    DOM_CHECK(Decide(evidence, Aggregation::Minimum, Comparator::AtMost, ratio(500)).satisfied);
    DOM_CHECK(Decide(evidence, Aggregation::Minimum, Comparator::Equals, ratio(500)).satisfied);
    DOM_CHECK(!Decide(evidence, Aggregation::Minimum, Comparator::AtLeast, ratio(501)).satisfied);
  } while (std::next_permutation(ratios.begin(), ratios.end()));
}

DOM_TEST(a_count_over_another_unit_is_never_satisfied) {
  const EvidenceSnapshot evidence =
      Values(EvidenceClass::Incident, "severity", Unit::Code, {3, 3});
  DOM_CHECK(!Decide(evidence, Aggregation::Count, Comparator::AtMost, Scalar::Count(0)).satisfied);
}

DOM_TEST(an_indeterminate_posture_ends_when_the_evidence_is_fresh_again) {
  Facility facility("fresh-again");
  facility.Open();
  // The evidence of second 1 is long stale in second 200.
  EvaluationRequest stale = facility.Evaluation(1000, 0, 1000);
  stale.context = facility.At(200000);
  const DecisionOutcome lost = Must(facility.coordinator->Evaluate(stale), "stale");
  DOM_CHECK_EQ(lost.decision.posture, Posture::Indeterminate);
  DOM_CHECK_EQ(lost.restrictions.restricted_services.size(), std::size_t{1});
  const DecisionOutcome back = facility.Evaluate(201000, 0, 1000);
  DOM_CHECK_EQ(back.decision.posture, Posture::Nominal);
  DOM_CHECK(back.restrictions.restricted_services.empty());
  DOM_CHECK_EQ(Must(facility.coordinator->GetStatus(), "status").posture, Posture::Nominal);
  // What may be applied is what the decision says.
  const AuthorizationOutcome issued =
      Must(facility.coordinator->Authorize(facility.Authorization(201500)), "authorize");
  DOM_CHECK(issued.authorization.restrictions.restricted_services.empty());
}

DOM_TEST(a_new_latch_has_its_own_cause) {
  Facility facility("latch-cause");
  facility.policy = WithLatchedRestricted();
  facility.Open();
  const DecisionOutcome restricted = facility.Evaluate(1000, 3, 400);
  DOM_CHECK_EQ(restricted.committed.latch.cause_digest, restricted.decision.digest());
  const DecisionOutcome emergency = facility.Evaluate(2000, 3, 400, 4000);
  DOM_CHECK_EQ(emergency.decision.posture, Posture::Emergency);
  DOM_CHECK_EQ(emergency.committed.latch.cause_digest, emergency.decision.digest());
}

DOM_TEST(a_latch_stays_while_a_more_restrictive_mode_is_due) {
  Facility facility("latch-due");
  facility.policy = WithLatchedRestricted();
  facility.Open();
  facility.Evaluate(1000, 3, 400);
  // The restricted mode could end, but the cooling margin asks for emergency.
  DOM_CHECK_ERR(facility.coordinator->ClearLatch(facility.Clear(100000, 2, 1000, 4000)),
                ErrorCode::NotPermitted);
  DOM_CHECK(Must(facility.coordinator->GetStatus(), "status").latched);
}
