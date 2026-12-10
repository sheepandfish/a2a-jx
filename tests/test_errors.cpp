// Mirrors a2a-python utils/errors.py: every typed error carries one JSON-RPC
// code, one HTTP status, one gRPC status name and one ErrorInfo reason.
#include "a2a/errors.hpp"

#include "test_framework.hpp"

namespace {

using a2atest::Expect;

struct Codes {
  int jsonrpc;
  int http;
  const char* grpc;
  const char* reason;
};

void Check(const a2a::A2AError& error, const Codes& codes, const std::string& name) {
  Expect(error.jsonrpc_code() == codes.jsonrpc, name + " jsonrpc_code");
  Expect(error.http_status() == codes.http, name + " http_status");
  Expect(error.grpc_status() == codes.grpc, name + " grpc_status");
  Expect(error.reason() == codes.reason, name + " reason");
  Expect(std::string(error.what()).size() > 0, name + " has a default message");
}

}  // namespace

void TestErrors() {
  Check(a2a::TaskNotFoundError(), {-32001, 404, "NOT_FOUND", "TASK_NOT_FOUND"}, "TaskNotFound");
  Check(a2a::TaskNotCancelableError(), {-32002, 400, "FAILED_PRECONDITION", "TASK_NOT_CANCELABLE"},
        "TaskNotCancelable");
  Check(a2a::PushNotificationNotSupportedError(),
        {-32003, 400, "FAILED_PRECONDITION", "PUSH_NOTIFICATION_NOT_SUPPORTED"}, "PushNotSupported");
  Check(a2a::UnsupportedOperationError(), {-32004, 400, "FAILED_PRECONDITION", "UNSUPPORTED_OPERATION"},
        "UnsupportedOperation");
  Check(a2a::ContentTypeNotSupportedError(),
        {-32005, 400, "INVALID_ARGUMENT", "CONTENT_TYPE_NOT_SUPPORTED"}, "ContentTypeNotSupported");
  Check(a2a::InvalidAgentResponseError(), {-32006, 500, "INTERNAL", "INVALID_AGENT_RESPONSE"},
        "InvalidAgentResponse");
  Check(a2a::ExtendedAgentCardNotConfiguredError(),
        {-32007, 400, "FAILED_PRECONDITION", "EXTENDED_AGENT_CARD_NOT_CONFIGURED"}, "ExtendedCard");
  Check(a2a::ExtensionSupportRequiredError(),
        {-32008, 400, "FAILED_PRECONDITION", "EXTENSION_SUPPORT_REQUIRED"}, "ExtensionRequired");
  Check(a2a::VersionNotSupportedError(), {-32009, 400, "FAILED_PRECONDITION", "VERSION_NOT_SUPPORTED"},
        "VersionNotSupported");
  Check(a2a::InvalidParamsError(), {-32602, 400, "INVALID_ARGUMENT", "INVALID_PARAMS"}, "InvalidParams");
  Check(a2a::InvalidRequestError(), {-32600, 400, "INVALID_ARGUMENT", "INVALID_REQUEST"},
        "InvalidRequest");
  Check(a2a::MethodNotFoundError(), {-32601, 404, "NOT_FOUND", "METHOD_NOT_FOUND"}, "MethodNotFound");
  Check(a2a::InternalError(), {-32603, 500, "INTERNAL", "INTERNAL_ERROR"}, "Internal");
  Check(a2a::JsonParseError(), {-32700, 400, "INVALID_ARGUMENT", "JSON_PARSE_ERROR"}, "JsonParse");

  // Custom messages override the defaults.
  Expect(std::string(a2a::TaskNotFoundError("Task t1 not found").what()) == "Task t1 not found",
         "custom message");
  // Every A2AError is catchable as the base class and as std::exception.
  a2atest::ExpectThrows<a2a::A2AError>([] { throw a2a::InvalidParamsError(); }, "base catch");
  a2atest::ExpectThrows<std::runtime_error>([] { throw a2a::InternalError(); }, "std catch");
  // Signing errors form their own hierarchy outside A2AError.
  a2atest::ExpectThrows<a2a::SignatureVerificationError>(
      [] { throw a2a::NoSignatureError("none"); }, "NoSignature is-a SignatureVerificationError");
  a2atest::ExpectThrows<a2a::SignatureVerificationError>(
      [] { throw a2a::InvalidSignaturesError("bad"); }, "InvalidSignatures is-a base");
  a2atest::ExpectThrows<std::runtime_error>([] { throw a2a::CanonicalizationError("jcs"); },
                                            "CanonicalizationError is runtime_error");
}
