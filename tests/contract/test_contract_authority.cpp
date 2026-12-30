// Degraded Operation Manager - what the README says about keys and authority.
#include <string>

#include "contract_common.hpp"

using namespace contract;

namespace {

[[nodiscard]] AcknowledgementRequest Acknowledgement(Facility& facility, AuthorizationId id) {
  AcknowledgementRequest request;
  request.envelope = facility.Envelope();
  request.authorization = id;
  request.adjacent_owner = "load-shedding";
  request.recorded_at_ms = Instant::FromValue(2500);
  request.detail = "batch paused";
  return request;
}

[[nodiscard]] VerificationRequest Verification(Facility& facility, AuthorizationId id) {
  VerificationRequest request;
  request.envelope = facility.Envelope();
  request.authorization = id;
  request.adjacent_owner = "power-metering";
  request.outcome = VerificationOutcome::Effective;
  request.observed_at_ms = Instant::FromValue(3000);
  request.effect_digest = Sha256::Of(std::string_view("effect"));
  return request;
}

[[nodiscard]] AuthorizationId Issue(Facility& facility, std::uint64_t now_ms) {
  return Must(facility.coordinator->Authorize(facility.Authorization(now_ms)), "authorize").authorization.id;
}

}  // namespace

DOM_TEST(a_retried_authorization_is_the_one_that_was_issued) {
  Facility facility("retry-authorize");
  facility.Open();
  facility.Evaluate(1000, 3, 400);
  const AuthorizationRequest request = facility.Authorization(1500);
  const AuthorizationOutcome first = Must(facility.coordinator->Authorize(request), "first");
  const AuthorizationId second = Issue(facility, 1600);
  DOM_CHECK(!(first.authorization.id == second));
  facility.Open();
  const AuthorizationOutcome again = Must(facility.coordinator->Authorize(request), "again");
  DOM_CHECK(again.replayed);
  DOM_CHECK_EQ(again.authorization.digest(), first.authorization.digest());
}

DOM_TEST(a_retried_evaluation_is_the_decision_it_made) {
  Facility facility("retry-evaluate");
  facility.Open();
  const EvaluationRequest request = facility.Evaluation(1000, 2, 1000);
  const DecisionOutcome first = Must(facility.coordinator->Evaluate(request), "first");
  facility.Evaluate(2000, 3, 400);
  const DecisionOutcome again = Must(facility.coordinator->Evaluate(request), "again");
  DOM_CHECK(again.replayed);
  DOM_CHECK_EQ(again.decision.sequence, first.decision.sequence);
  DOM_CHECK_EQ(again.decision.posture, Posture::Conserve);
  DOM_CHECK_EQ(again.decision.verdict, first.decision.verdict);
  DOM_CHECK_EQ(again.restrictions.digest(), first.restrictions.digest());
  DOM_CHECK(again.decision.trace.ToText().find(first.decision.digest().ToHex()) != std::string::npos);
}

DOM_TEST(one_key_names_one_acknowledgement) {
  Facility facility("key-acknowledge");
  facility.Open();
  facility.Evaluate(1000, 3, 400);
  const AuthorizationId first = Issue(facility, 1500);
  const AuthorizationId second = Issue(facility, 1600);
  const AcknowledgementRequest request = Acknowledgement(facility, first);
  Must(facility.coordinator->RecordAcknowledgement(request), "acknowledge");
  AcknowledgementRequest other = request;
  other.authorization = second;
  DOM_CHECK_ERR(facility.coordinator->RecordAcknowledgement(other), ErrorCode::Conflict);
  other = request;
  other.adjacent_owner = "cooling";
  DOM_CHECK_ERR(facility.coordinator->RecordAcknowledgement(other), ErrorCode::Conflict);
  other = request;
  other.detail = "nothing paused";
  DOM_CHECK_ERR(facility.coordinator->RecordAcknowledgement(other), ErrorCode::Conflict);
  DOM_CHECK(Must(facility.coordinator->RecordAcknowledgement(request), "retry").replayed);
}

DOM_TEST(one_key_names_one_verification) {
  Facility facility("key-verify");
  facility.Open();
  facility.Evaluate(1000, 3, 400);
  const AuthorizationId first = Issue(facility, 1500);
  const AuthorizationId second = Issue(facility, 1600);
  const VerificationRequest request = Verification(facility, first);
  Must(facility.coordinator->RecordEffectVerification(request), "verify");
  VerificationRequest other = request;
  other.authorization = second;
  DOM_CHECK_ERR(facility.coordinator->RecordEffectVerification(other), ErrorCode::Conflict);
  other = request;
  other.adjacent_owner = "somebody";
  DOM_CHECK_ERR(facility.coordinator->RecordEffectVerification(other), ErrorCode::Conflict);
  DOM_CHECK(Must(facility.coordinator->RecordEffectVerification(request), "retry").replayed);
}

DOM_TEST(a_retried_verification_keeps_its_stale_mark) {
  Facility facility("retry-verify");
  facility.Open();
  facility.Evaluate(1000, 2, 1000);
  const AuthorizationId bound = Issue(facility, 1500);
  facility.Evaluate(2000, 3, 400);
  const VerificationRequest request = Verification(facility, bound);
  DOM_CHECK(Must(facility.coordinator->RecordEffectVerification(request), "verify").stale_binding);
  DOM_CHECK(Must(facility.coordinator->RecordEffectVerification(request), "retry").stale_binding);
}

DOM_TEST(a_retried_latch_clear_reports_the_clear) {
  Facility facility("retry-clear");
  facility.Open();
  facility.Evaluate(1000, 3, 400, 4000);
  const LatchClearRequest request = facility.Clear(100000, 0, 1000);
  DOM_CHECK(Must(facility.coordinator->ClearLatch(request), "clear").cleared);
  const LatchClearOutcome again = Must(facility.coordinator->ClearLatch(request), "retry");
  DOM_CHECK(again.replayed);
  DOM_CHECK(again.cleared);
  LatchClearRequest other = request;
  other.authority_reference = "somebody-else";
  DOM_CHECK_ERR(facility.coordinator->ClearLatch(other), ErrorCode::Conflict);
}

DOM_TEST(an_authorization_carries_the_restrictions_of_its_decision) {
  Facility facility("other-policy");
  facility.Open();
  const DecisionOutcome decided = facility.Evaluate(1000, 3, 400);
  DOM_CHECK(!decided.restrictions.restricted_services.empty());
  const PolicyDocument original = facility.policy;
  // A policy without the mode in force restricts nothing: nobody may be told so.
  for (ModeDefinition& mode : facility.policy.modes) {
    if (mode.id == decided.decision.mode) {
      mode.id = ModeId::FromValue(77);
    }
  }
  facility.Open();
  DOM_CHECK_ERR(facility.coordinator->Authorize(facility.Authorization(1500)),
                ErrorCode::PreconditionFailed);
  // A policy that restricts another service needs a decision of its own.
  facility.policy = original;
  for (ModeDefinition& mode : facility.policy.modes) {
    if (mode.id == decided.decision.mode) {
      mode.restrictions.pop_back();
    }
  }
  facility.Open();
  DOM_CHECK_ERR(facility.coordinator->Authorize(facility.Authorization(1600)),
                ErrorCode::PreconditionFailed);
  const DecisionOutcome renewed = facility.Evaluate(1700, 3, 400);
  DOM_CHECK(renewed.state_changed);
  const AuthorizationOutcome issued =
      Must(facility.coordinator->Authorize(facility.Authorization(1800)), "authorize");
  DOM_CHECK_EQ(issued.authorization.bound_decision, renewed.decision.sequence);
  DOM_CHECK_EQ(issued.authorization.restrictions.digest(), renewed.restrictions.digest());
}
