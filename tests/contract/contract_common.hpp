// Degraded Operation Manager - what the contract cases share.
#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "dom/dom.hpp"
#include "testkit/fixtures.hpp"
#include "testkit/process.hpp"
#include "testkit/testkit.hpp"

namespace contract {

using namespace dom;

template <class T>
T Must(Result<T> result, const char* what) {
  if (!result.has_value()) {
    dom::test::Fail(std::string(what) + ": " + result.status().ToString(), __FILE__, __LINE__);
    throw dom::test::CaseAborted{};
  }
  return std::move(result.value());
}

/// One store with an authority over it that the case can close and open again.
struct Facility {
  dom::test::TempDir directory;
  PolicyDocument policy = dom::test::MakePolicy();
  std::unique_ptr<Coordinator> coordinator;
  std::uint64_t keys = 0;

  explicit Facility(const std::string& label)
      : directory(Must(dom::test::TempDir::Create("contract-" + label), "directory")) {}

  void Open() {
    coordinator.reset();
    CoordinatorOptions options =
        dom::test::MakeCoordinatorOptions(directory.path(), policy, 1000);
    coordinator = Must(Coordinator::Open(options), "open");
    const CoordinatorStatus status = Must(coordinator->GetStatus(), "status");
    if (!status.epoch_adopted) {
      AdoptEpochRequest adopt;
      adopt.expected_epoch = status.epoch;
      adopt.new_incarnation = Incarnation::FromValue(status.incarnation.value() + 1);
      adopt.authority_reference = "contract";
      Must(coordinator->AdoptEpoch(adopt), "adopt");
    }
  }

  /// An envelope with a key of its own that expects the state as it is.
  [[nodiscard]] RequestEnvelope Envelope() {
    const CoordinatorStatus status = Must(coordinator->GetStatus(), "status");
    RequestEnvelope envelope;
    envelope.idempotency_key = Sha256::Of("contract-" + std::to_string(++keys));
    envelope.expected_state_sequence = status.state_sequence;
    envelope.expected_epoch = status.epoch;
    return envelope;
  }

  [[nodiscard]] EvaluationContext At(std::uint64_t now_ms) {
    const CoordinatorStatus status = Must(coordinator->GetStatus(), "status");
    return EvaluationContext{status.epoch, status.incarnation, Instant::FromValue(now_ms),
                             Tick::FromValue(now_ms)};
  }

  [[nodiscard]] EvaluationRequest Evaluation(std::uint64_t now_ms, std::int64_t severity,
                                             std::int64_t redundancy, std::int64_t margin = 25000) {
    dom::test::EvidenceOptions options;
    options.revision = now_ms;
    options.observed_at_ms = now_ms;
    options.severity = severity;
    options.redundancy = redundancy;
    options.cooling_margin = margin;
    EvaluationRequest request;
    request.envelope = Envelope();
    request.context = At(now_ms);
    request.evidence = dom::test::MakeEvidence(options);
    return request;
  }

  DecisionOutcome Evaluate(std::uint64_t now_ms, std::int64_t severity, std::int64_t redundancy,
                           std::int64_t margin = 25000) {
    return Must(coordinator->Evaluate(Evaluation(now_ms, severity, redundancy, margin)), "evaluate");
  }

  [[nodiscard]] AuthorizationRequest Authorization(std::uint64_t now_ms) {
    AuthorizationRequest request;
    request.envelope = Envelope();
    request.now_ms = Instant::FromValue(now_ms);
    request.ttl_ms = Duration::FromValue(60000);
    return request;
  }

  [[nodiscard]] LatchClearRequest Clear(std::uint64_t now_ms, std::int64_t severity,
                                        std::int64_t redundancy, std::int64_t margin = 25000) {
    const EvaluationRequest evaluation = Evaluation(now_ms, severity, redundancy, margin);
    LatchClearRequest request;
    request.envelope = evaluation.envelope;
    request.context = evaluation.context;
    request.evidence = evaluation.evidence;
    request.authority_reference = "shift-lead";
    request.latch_cause_digest = coordinator->state().committed.latch.cause_digest;
    return request;
  }
};

}  // namespace contract
