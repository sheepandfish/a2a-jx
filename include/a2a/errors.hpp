#pragma once

#include "a2a/export.hpp"

#include <stdexcept>
#include <string>

#if defined(_MSC_VER)
#  pragma warning(push)
#  pragma warning(disable : 4251 4275)
#endif

namespace a2a {

// One A2A failure, with the three wire codes from a2a-python utils/errors.py.
class A2A_API A2AError : public std::runtime_error {
 public:
  A2AError(const std::string& message,
           int jsonrpc_code,
           int http_status,
           const char* grpc_status,
           const char* reason);
  ~A2AError() override;

  int jsonrpc_code() const noexcept;
  int http_status() const noexcept;
  const std::string& grpc_status() const noexcept;
  const std::string& reason() const noexcept;

 private:
  int jsonrpc_code_;
  int http_status_;
  std::string grpc_status_;
  std::string reason_;
};

class A2A_API TaskNotFoundError : public A2AError {
 public:
  explicit TaskNotFoundError(const std::string& message = "Task not found");
};

class A2A_API TaskNotCancelableError : public A2AError {
 public:
  explicit TaskNotCancelableError(
      const std::string& message = "Task cannot be canceled");
};

class A2A_API PushNotificationNotSupportedError : public A2AError {
 public:
  explicit PushNotificationNotSupportedError(
      const std::string& message = "Push Notification is not supported");
};

class A2A_API UnsupportedOperationError : public A2AError {
 public:
  explicit UnsupportedOperationError(
      const std::string& message = "This operation is not supported");
};

class A2A_API ContentTypeNotSupportedError : public A2AError {
 public:
  explicit ContentTypeNotSupportedError(
      const std::string& message = "Incompatible content types");
};

class A2A_API InvalidAgentResponseError : public A2AError {
 public:
  explicit InvalidAgentResponseError(
      const std::string& message = "Invalid agent response");
};

class A2A_API ExtendedAgentCardNotConfiguredError : public A2AError {
 public:
  explicit ExtendedAgentCardNotConfiguredError(
      const std::string& message =
          "Authenticated Extended Card is not configured");
};

class A2A_API InvalidParamsError : public A2AError {
 public:
  explicit InvalidParamsError(const std::string& message = "Invalid params");
};

class A2A_API InvalidRequestError : public A2AError {
 public:
  explicit InvalidRequestError(const std::string& message = "Invalid Request");
};

class A2A_API MethodNotFoundError : public A2AError {
 public:
  explicit MethodNotFoundError(const std::string& message = "Method not found");
};

class A2A_API JsonParseError : public A2AError {
 public:
  explicit JsonParseError(
      const std::string& message = "Invalid JSON payload");
};

class A2A_API ExtensionSupportRequiredError : public A2AError {
 public:
  explicit ExtensionSupportRequiredError(
      const std::string& message = "Extension support required");
};

class A2A_API VersionNotSupportedError : public A2AError {
 public:
  explicit VersionNotSupportedError(
      const std::string& message = "Version not supported");
};

class A2A_API InternalError : public A2AError {
 public:
  explicit InternalError(const std::string& message = "Internal error");
};

class A2A_API CanonicalizationError : public std::runtime_error {
 public:
  explicit CanonicalizationError(const std::string& message);
};

class A2A_API SignatureVerificationError : public std::runtime_error {
 public:
  explicit SignatureVerificationError(const std::string& message);
};

class A2A_API NoSignatureError : public SignatureVerificationError {
 public:
  explicit NoSignatureError(const std::string& message);
};

class A2A_API InvalidSignaturesError : public SignatureVerificationError {
 public:
  explicit InvalidSignaturesError(const std::string& message);
};

}  // namespace a2a

#if defined(_MSC_VER)
#  pragma warning(pop)
#endif
