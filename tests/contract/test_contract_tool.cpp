// Degraded Operation Manager - what the command line tools promise.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <string>

#include "contract_common.hpp"

using namespace contract;

namespace {

struct Answer {
  int exit_code = -1;
  std::string text;
};

struct Desk {
  dom::test::TempDir directory;
  std::filesystem::path root;

  explicit Desk(const std::string& label)
      : directory(Must(dom::test::TempDir::Create("contract-tool-" + label), "directory")),
        root(std::u8string(directory.path().begin(), directory.path().end())) {}

  [[nodiscard]] std::wstring Path(const std::wstring& name) const { return (root / name).wstring(); }

  void Save(const std::wstring& name, const std::string& text) const {
    std::ofstream stream(root / name, std::ios::binary | std::ios::trunc);
    stream << text;
  }

  /// Runs dom_cli to its end; its answer goes to a file, or to a handle that
  /// takes nothing.
  [[nodiscard]] Answer Cli(const std::vector<std::wstring>& arguments, bool writable = true) const {
    std::wstring command = L"\"" + std::filesystem::path(DOM_CLI_PATH).wstring() + L"\"";
    for (const std::wstring& argument : arguments) {
      command += L" \"" + argument + L"\"";
    }
    const std::filesystem::path out = root / "answer.txt";
    Save(L"answer.txt", "");
    SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE handle = CreateFileW(out.c_str(), writable ? GENERIC_WRITE : GENERIC_READ,
                                FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = handle;
    startup.hStdError = handle;
    PROCESS_INFORMATION process{};
    std::vector<wchar_t> line(command.begin(), command.end());
    line.push_back(L'\0');
    const BOOL started = CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                                        nullptr, nullptr, &startup, &process);
    CloseHandle(handle);
    Answer answer;
    if (started == 0) {
      dom::test::Fail("dom_cli could not be started", __FILE__, __LINE__);
      return answer;
    }
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    answer.exit_code = static_cast<int>(code);
    std::ifstream stream(out, std::ios::binary);
    std::ostringstream content;
    content << stream.rdbuf();
    answer.text = content.str();
    return answer;
  }

  void Prepare() const {
    Save(L"policy.txt", EncodePolicyText(dom::test::MakePolicy()));
    dom::test::EvidenceOptions options;
    options.severity = 3;
    options.redundancy = 400;
    Save(L"evidence.txt", EncodeEvidenceText(dom::test::MakeEvidence(options)));
  }

  [[nodiscard]] std::vector<std::wstring> Evaluate(const std::vector<std::wstring>& more = {}) const {
    std::vector<std::wstring> arguments = {L"evaluate", L"--store", Path(L"store"), L"--policy", Path(L"policy.txt"),
                                           L"--evidence", Path(L"evidence.txt"), L"--incarnation", L"7",
                                           L"--now-ms", L"1000"};
    arguments.insert(arguments.end(), more.begin(), more.end());
    return arguments;
  }
};

}  // namespace

DOM_TEST(a_malformed_key_is_refused_before_anything_changes) {
  Desk desk("key");
  desk.Prepare();
  const Answer answer = desk.Cli(desk.Evaluate({L"--key", L"not-a-digest"}));
  DOM_CHECK_EQ(answer.exit_code, 2);
  DOM_CHECK(answer.text.find("key must be 64 hex characters") != std::string::npos);
  DOM_CHECK(!std::filesystem::exists(desk.root / "store"));
  DOM_CHECK_EQ(desk.Cli(desk.Evaluate({L"--key", std::wstring(64, L'a')})).exit_code, 0);
}

DOM_TEST(arguments_that_mean_nothing_are_refused) {
  Desk desk("arguments");
  desk.Prepare();
  DOM_CHECK_EQ(desk.Cli(desk.Evaluate({L"--tik", L"5"})).exit_code, 2);
  DOM_CHECK_EQ(desk.Cli(desk.Evaluate({L"--now-ms", L"2000"})).exit_code, 2);
  DOM_CHECK_EQ(desk.Cli(desk.Evaluate({L"surplus"})).exit_code, 2);
  DOM_CHECK_EQ(desk.Cli(desk.Evaluate({L"--authority", L"--tick"})).exit_code, 2);
  DOM_CHECK(!std::filesystem::exists(desk.root / "store"));
}

DOM_TEST(every_path_may_hold_any_letter) {
  Desk desk("letters");
  desk.Prepare();
  std::filesystem::rename(desk.root / "policy.txt", desk.root / L"r\u00e8gles-\u65e5\u672c.txt");
  const Answer answer =
      desk.Cli({L"evaluate", L"--store", desk.Path(L"st\u00f6re-\u65e5\u672c"), L"--policy",
                desk.Path(L"r\u00e8gles-\u65e5\u672c.txt"), L"--evidence", desk.Path(L"evidence.txt"),
                L"--incarnation", L"7", L"--now-ms", L"1000"});
  DOM_CHECK_EQ(answer.exit_code, 0);
  DOM_CHECK(std::filesystem::exists(desk.root / L"st\u00f6re-\u65e5\u672c" / "store.lock"));
}

DOM_TEST(a_status_turns_no_directory_into_a_store) {
  Desk desk("status");
  std::filesystem::create_directory(desk.root / "documents");
  DOM_CHECK_EQ(desk.Cli({L"status", L"--store", desk.Path(L"documents")}).exit_code, 2);
  DOM_CHECK(std::filesystem::is_empty(desk.root / "documents"));
}

DOM_TEST(an_answer_that_cannot_be_written_is_a_failure) {
  Desk desk("output");
  desk.Prepare();
  DOM_CHECK_EQ(desk.Cli(desk.Evaluate()).exit_code, 0);
  DOM_CHECK_EQ(desk.Cli({L"status", L"--store", desk.Path(L"store")}, false).exit_code, 2);
  DOM_CHECK_EQ(desk.Cli({L"status", L"--store", desk.Path(L"store")}).exit_code, 0);
}

DOM_TEST(an_authority_survives_a_command_it_cannot_understand) {
  Desk desk("authority");
  desk.Prepare();
  auto holder = Must(dom::test::ChildProcess::Spawn(
                         DOM_AUTHORITY_PATH, {"--store", (desk.root / "store").string(), "--policy",
                                              (desk.root / "policy.txt").string(), "--incarnation", "7"}),
                     "dom_authority");
  DOM_CHECK(Must(holder.ReadLine(), "ready").rfind("ready epoch=1", 0) == 0);
  for (const char* command : {"evaluate --evidence", "authorize --ttl-ms 5 --tll 5", "status now"}) {
    DOM_CHECK_OK(holder.WriteLine(command));
    // The reason may come first, on the same pipe.
    auto refused = holder.ReadLine();
    while (refused.has_value() && refused.value().rfind("error: ", 0) == 0) {
      refused = holder.ReadLine();
    }
    DOM_CHECK(refused.has_value() && refused.value().rfind("err command-failed", 0) == 0);
  }
  DOM_CHECK_OK(holder.WriteLine("status"));
  const auto status = holder.ReadLine();
  DOM_CHECK(status.has_value() && status.value().rfind("state-sequence 1 ", 0) == 0);
  static_cast<void>(holder.WriteLine("exit"));
  holder.CloseInput();
  DOM_CHECK_EQ(Must(holder.WaitForExit(), "exit"), 0u);
}
