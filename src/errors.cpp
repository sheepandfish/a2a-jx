#include "a2a/errors.hpp"

namespace a2a {

A2AError::A2AError(const std::string& message,
                   int jsonrpc_code,
                   int http_status,
                   const char* grpc_status,
                   const char* reason)
    : std::runtime_error(message),
      jsonrpc_code_(jsonrpc_code),
      http_status_(http_status),
      grpc_status_(grpc_status),
      reason_(reason) {}

A2AError::~A2AError() = default;

int A2AError::jsonrpc_code() const noexcept { return jsonrpc_code_; }
int A2AError::http_status() const noexcept { return http_status_; }
const std::string& A2AError::grpc_status() const noexcept { return grpc_status_; }
const std::string& A2AError::reason() const noexcept { return reason_; }

TaskNotFoundError::TaskNotFoundError(const std::string& message)
    : A2AError(message, -32001, 404, "NOT_FOUND", "TASK_NOT_FOUND") {}

TaskNotCancelableError::TaskNotCancelableError(const std::string& message)
    : A2AError(message, -32002, 400, "FAILED_PRECONDITION", "TASK_NOT_CANCELABLE") {}

PushNotificationNotSupportedError::PushNotificationNotSupportedError(
    const std::string& message)
    : A2AError(message, -32003, 400, "FAILED_PRECONDITION",
               "PUSH_NOTIFICATION_NOT_SUPPORTED") {}

UnsupportedOperationError::UnsupportedOperationError(const std::string& message)
    : A2AError(message, -32004, 400, "FAILED_PRECONDITION", "UNSUPPORTED_OPERATION") {}

ContentTypeNotSupportedError::ContentTypeNotSupportedError(const std::string& message)
    : A2AError(message, -32005, 400, "INVALID_ARGUMENT", "CONTENT_TYPE_NOT_SUPPORTED") {}

InvalidAgentResponseError::InvalidAgentResponseError(const std::string& message)
    : A2AError(message, -32006, 500, "INTERNAL", "INVALID_AGENT_RESPONSE") {}

ExtendedAgentCardNotConfiguredError::ExtendedAgentCardNotConfiguredError(
    const std::string& message)
    : A2AError(message, -32007, 400, "FAILED_PRECONDITION",
               "EXTENDED_AGENT_CARD_NOT_CONFIGURED") {}

ExtensionSupportRequiredError::ExtensionSupportRequiredError(
    const std::string& message)
    : A2AError(message, -32008, 400, "FAILED_PRECONDITION",
               "EXTENSION_SUPPORT_REQUIRED") {}

VersionNotSupportedError::VersionNotSupportedError(const std::string& message)
    : A2AError(message, -32009, 400, "FAILED_PRECONDITION", "VERSION_NOT_SUPPORTED") {}

InvalidParamsError::InvalidParamsError(const std::string& message)
    : A2AError(message, -32602, 400, "INVALID_ARGUMENT", "INVALID_PARAMS") {}

InvalidRequestError::InvalidRequestError(const std::string& message)
    : A2AError(message, -32600, 400, "INVALID_ARGUMENT", "INVALID_REQUEST") {}

MethodNotFoundError::MethodNotFoundError(const std::string& message)
    : A2AError(message, -32601, 404, "NOT_FOUND", "METHOD_NOT_FOUND") {}

InternalError::InternalError(const std::string& message)
    : A2AError(message, -32603, 500, "INTERNAL", "INTERNAL_ERROR") {}

JsonParseError::JsonParseError(const std::string& message)
    : A2AError(message, -32700, 400, "INVALID_ARGUMENT", "JSON_PARSE_ERROR") {}

CanonicalizationError::CanonicalizationError(const std::string& message)
    : std::runtime_error(message) {}

SignatureVerificationError::SignatureVerificationError(const std::string& message)
    : std::runtime_error(message) {}

NoSignatureError::NoSignatureError(const std::string& message)
    : SignatureVerificationError(message) {}

InvalidSignaturesError::InvalidSignaturesError(const std::string& message)
    : SignatureVerificationError(message) {}

}  // namespace a2a
