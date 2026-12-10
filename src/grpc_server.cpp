#include "grpc_server.hpp"

#include "compat.hpp"
#include "util.hpp"

#include "a2a/constants.hpp"

#include "a2a.grpc.pb.h"
#include "a2a_v0_3.grpc.pb.h"

#include <grpcpp/grpcpp.h>

#include <thread>

#include "windows_cleanup.hpp"

namespace a2a {
namespace {

std::string Metadata(const grpc::ServerContext* context, const std::string& key) {
  const auto& metadata = context->client_metadata();
  const auto found = metadata.find(key);
  if (found == metadata.end()) return {};
  return std::string(found->second.data(), found->second.size());
}

ServerCallContext FromGrpc(grpc::ServerContext* context) {
  ServerCallContext call;
  std::string version = Metadata(context, "a2a-version");
  if (version.empty()) version = kProtocolVersion03;
  call.headers[kVersionHeader] = version;
  const std::string authorization = Metadata(context, "authorization");
  if (!authorization.empty()) call.headers["Authorization"] = authorization;
  return call;
}

grpc::Status AsStatus(const A2AError& error) {
  grpc::StatusCode code = grpc::StatusCode::INTERNAL;
  if (error.grpc_status() == "NOT_FOUND") code = grpc::StatusCode::NOT_FOUND;
  else if (error.grpc_status() == "INVALID_ARGUMENT") code = grpc::StatusCode::INVALID_ARGUMENT;
  else if (error.grpc_status() == "FAILED_PRECONDITION") code = grpc::StatusCode::FAILED_PRECONDITION;
  return grpc::Status(code, error.what());
}

void Require(const ServerCallContext& call, const std::string& expected) {
  if (!VersionCompatible(call.headers.at(kVersionHeader), expected)) {
    throw VersionNotSupportedError("A2A-Version is not supported for this method");
  }
}

template <typename Request, typename Response, typename Fn>
grpc::Status CallV1(grpc::ServerContext* context, const Request* request, Response* response, Fn&& fn) {
  try {
    ServerCallContext call = FromGrpc(context);
    Require(call, kProtocolVersion10);
    context->AddInitialMetadata("a2a-version", kProtocolVersion10);
    *response = fn(*request, call);
    return grpc::Status::OK;
  } catch (const A2AError& error) {
    return AsStatus(error);
  } catch (const std::exception& error) {
    return grpc::Status(grpc::StatusCode::INTERNAL, error.what());
  }
}

}  // namespace

class V1Service final : public lf::a2a::v1::A2AService::Service {
 public:
  explicit V1Service(Runtime& runtime) : runtime_(runtime) {}

  grpc::Status SendMessage(grpc::ServerContext* context, const lf::a2a::v1::SendMessageRequest* request,
                           lf::a2a::v1::SendMessageResponse* response) override {
    return CallV1(context, request, response, [&](const auto& in, const ServerCallContext& call) {
      return runtime_.SendMessage(in, call);
    });
  }

  grpc::Status SendStreamingMessage(grpc::ServerContext* context, const lf::a2a::v1::SendMessageRequest* request,
                                    grpc::ServerWriter<lf::a2a::v1::StreamResponse>* writer) override {
    try {
      ServerCallContext call = FromGrpc(context);
      Require(call, kProtocolVersion10);
      context->AddInitialMetadata("a2a-version", kProtocolVersion10);
      runtime_.SendMessageStream(*request, call, [&](const lf::a2a::v1::StreamResponse& event) {
        return writer->Write(event);
      });
      return grpc::Status::OK;
    } catch (const A2AError& error) {
      return AsStatus(error);
    } catch (const std::exception& error) {
      return grpc::Status(grpc::StatusCode::INTERNAL, error.what());
    }
  }

  grpc::Status GetTask(grpc::ServerContext* context, const lf::a2a::v1::GetTaskRequest* request,
                       lf::a2a::v1::Task* response) override {
    return CallV1(context, request, response, [&](const auto& in, const ServerCallContext& call) {
      return runtime_.GetTask(in, call);
    });
  }

  grpc::Status ListTasks(grpc::ServerContext* context, const lf::a2a::v1::ListTasksRequest* request,
                         lf::a2a::v1::ListTasksResponse* response) override {
    return CallV1(context, request, response, [&](const auto& in, const ServerCallContext& call) {
      return runtime_.ListTasks(in, call);
    });
  }

  grpc::Status CancelTask(grpc::ServerContext* context, const lf::a2a::v1::CancelTaskRequest* request,
                          lf::a2a::v1::Task* response) override {
    return CallV1(context, request, response, [&](const auto& in, const ServerCallContext& call) {
      return runtime_.CancelTask(in, call);
    });
  }

  grpc::Status SubscribeToTask(grpc::ServerContext* context, const lf::a2a::v1::SubscribeToTaskRequest* request,
                               grpc::ServerWriter<lf::a2a::v1::StreamResponse>* writer) override {
    try {
      ServerCallContext call = FromGrpc(context);
      Require(call, kProtocolVersion10);
      runtime_.Subscribe(*request, call, [&](const lf::a2a::v1::StreamResponse& event) {
        return writer->Write(event);
      });
      return grpc::Status::OK;
    } catch (const A2AError& error) {
      return AsStatus(error);
    } catch (const std::exception& error) {
      return grpc::Status(grpc::StatusCode::INTERNAL, error.what());
    }
  }

  grpc::Status CreateTaskPushNotificationConfig(
      grpc::ServerContext* context, const lf::a2a::v1::TaskPushNotificationConfig* request,
      lf::a2a::v1::TaskPushNotificationConfig* response) override {
    return CallV1(context, request, response, [&](const auto& in, const ServerCallContext& call) {
      return runtime_.CreatePush(in, call);
    });
  }

  grpc::Status GetTaskPushNotificationConfig(
      grpc::ServerContext* context, const lf::a2a::v1::GetTaskPushNotificationConfigRequest* request,
      lf::a2a::v1::TaskPushNotificationConfig* response) override {
    return CallV1(context, request, response, [&](const auto& in, const ServerCallContext& call) {
      return runtime_.GetPush(in, call);
    });
  }

  grpc::Status ListTaskPushNotificationConfigs(
      grpc::ServerContext* context, const lf::a2a::v1::ListTaskPushNotificationConfigsRequest* request,
      lf::a2a::v1::ListTaskPushNotificationConfigsResponse* response) override {
    return CallV1(context, request, response, [&](const auto& in, const ServerCallContext& call) {
      return runtime_.ListPush(in, call);
    });
  }

  grpc::Status DeleteTaskPushNotificationConfig(
      grpc::ServerContext* context, const lf::a2a::v1::DeleteTaskPushNotificationConfigRequest* request,
      google::protobuf::Empty* response) override {
    return CallV1(context, request, response, [&](const auto& in, const ServerCallContext& call) {
      runtime_.DeletePush(in, call);
      return google::protobuf::Empty();
    });
  }

  grpc::Status GetExtendedAgentCard(grpc::ServerContext* context,
                                    const lf::a2a::v1::GetExtendedAgentCardRequest*,
                                    lf::a2a::v1::AgentCard* response) override {
    try {
      ServerCallContext call = FromGrpc(context);
      Require(call, kProtocolVersion10);
      *response = runtime_.extended_card(call);
      return grpc::Status::OK;
    } catch (const A2AError& error) {
      return AsStatus(error);
    } catch (const std::exception& error) {
      return grpc::Status(grpc::StatusCode::INTERNAL, error.what());
    }
  }

 private:
  Runtime& runtime_;
};

template <typename Out, typename In>
Out AsV1(const In& message, const std::string& method) {
  Out out;
  FromJson(V03ParamsToV1Json(method, ToJson(message)), &out);
  return out;
}

template <typename Out, typename In>
Out AsV03(const In& message) {
  Out out;
  FromJson(V1ResultToV03ProtoJson(ToJson(message)), &out);
  return out;
}

::a2a::v1::AgentCard LegacyCard(const lf::a2a::v1::AgentCard& card) {
  ::a2a::v1::AgentCard out;
  out.set_name(card.name());
  out.set_description(card.description());
  out.set_version(card.version());
  if (card.supported_interfaces_size() > 0) {
    out.set_url(card.supported_interfaces(0).url());
    out.set_preferred_transport(card.supported_interfaces(0).protocol_binding());
    out.set_protocol_version(card.supported_interfaces(0).protocol_version());
    for (int i = 1; i < card.supported_interfaces_size(); ++i) {
      auto* extra = out.add_additional_interfaces();
      extra->set_url(card.supported_interfaces(i).url());
      extra->set_transport(card.supported_interfaces(i).protocol_binding());
    }
  }
  out.mutable_capabilities()->set_streaming(card.capabilities().streaming());
  out.mutable_capabilities()->set_push_notifications(card.capabilities().push_notifications());
  return out;
}

class V03Service final : public ::a2a::v1::A2AService::Service {
 public:
  explicit V03Service(Runtime& runtime) : runtime_(runtime) {}

  grpc::Status SendMessage(grpc::ServerContext* context, const ::a2a::v1::SendMessageRequest* request,
                           ::a2a::v1::SendMessageResponse* response) override {
    try {
      ServerCallContext call = FromGrpc(context);
      Require(call, kProtocolVersion03);
      auto v1 = AsV1<lf::a2a::v1::SendMessageRequest>(*request, "SendMessage");
      *response = AsV03<::a2a::v1::SendMessageResponse>(runtime_.SendMessage(v1, call));
      return grpc::Status::OK;
    } catch (const A2AError& error) {
      return AsStatus(error);
    } catch (const std::exception& error) {
      return grpc::Status(grpc::StatusCode::INTERNAL, error.what());
    }
  }

  grpc::Status SendStreamingMessage(grpc::ServerContext* context, const ::a2a::v1::SendMessageRequest* request,
                                    grpc::ServerWriter<::a2a::v1::StreamResponse>* writer) override {
    try {
      ServerCallContext call = FromGrpc(context);
      Require(call, kProtocolVersion03);
      auto v1 = AsV1<lf::a2a::v1::SendMessageRequest>(*request, "SendStreamingMessage");
      runtime_.SendMessageStream(v1, call, [&](const lf::a2a::v1::StreamResponse& event) {
        return writer->Write(AsV03<::a2a::v1::StreamResponse>(event));
      });
      return grpc::Status::OK;
    } catch (const A2AError& error) {
      return AsStatus(error);
    } catch (const std::exception& error) {
      return grpc::Status(grpc::StatusCode::INTERNAL, error.what());
    }
  }

  grpc::Status GetTask(grpc::ServerContext* context, const ::a2a::v1::GetTaskRequest* request,
                       ::a2a::v1::Task* response) override {
    try {
      ServerCallContext call = FromGrpc(context);
      Require(call, kProtocolVersion03);
      *response = AsV03<::a2a::v1::Task>(runtime_.GetTask(AsV1<lf::a2a::v1::GetTaskRequest>(*request, "GetTask"), call));
      return grpc::Status::OK;
    } catch (const A2AError& error) {
      return AsStatus(error);
    } catch (const std::exception& error) {
      return grpc::Status(grpc::StatusCode::INTERNAL, error.what());
    }
  }

  grpc::Status CancelTask(grpc::ServerContext* context, const ::a2a::v1::CancelTaskRequest* request,
                          ::a2a::v1::Task* response) override {
    try {
      ServerCallContext call = FromGrpc(context);
      Require(call, kProtocolVersion03);
      *response = AsV03<::a2a::v1::Task>(
          runtime_.CancelTask(AsV1<lf::a2a::v1::CancelTaskRequest>(*request, "CancelTask"), call));
      return grpc::Status::OK;
    } catch (const A2AError& error) {
      return AsStatus(error);
    } catch (const std::exception& error) {
      return grpc::Status(grpc::StatusCode::INTERNAL, error.what());
    }
  }

  grpc::Status TaskSubscription(grpc::ServerContext* context, const ::a2a::v1::TaskSubscriptionRequest* request,
                                grpc::ServerWriter<::a2a::v1::StreamResponse>* writer) override {
    try {
      ServerCallContext call = FromGrpc(context);
      Require(call, kProtocolVersion03);
      auto v1 = AsV1<lf::a2a::v1::SubscribeToTaskRequest>(*request, "SubscribeToTask");
      runtime_.Subscribe(v1, call, [&](const lf::a2a::v1::StreamResponse& event) {
        return writer->Write(AsV03<::a2a::v1::StreamResponse>(event));
      });
      return grpc::Status::OK;
    } catch (const A2AError& error) {
      return AsStatus(error);
    } catch (const std::exception& error) {
      return grpc::Status(grpc::StatusCode::INTERNAL, error.what());
    }
  }

  grpc::Status GetAgentCard(grpc::ServerContext*, const ::a2a::v1::GetAgentCardRequest*,
                            ::a2a::v1::AgentCard* response) override {
    *response = LegacyCard(runtime_.card());
    return grpc::Status::OK;
  }

  grpc::Status CreateTaskPushNotificationConfig(
      grpc::ServerContext* context, const ::a2a::v1::CreateTaskPushNotificationConfigRequest* request,
      ::a2a::v1::TaskPushNotificationConfig* response) override {
    try {
      ServerCallContext call = FromGrpc(context);
      Require(call, kProtocolVersion03);
      auto created = runtime_.CreatePush(
          AsV1<lf::a2a::v1::TaskPushNotificationConfig>(*request, "CreateTaskPushNotificationConfig"), call);
      *response = AsV03<::a2a::v1::TaskPushNotificationConfig>(created);
      return grpc::Status::OK;
    } catch (const A2AError& error) {
      return AsStatus(error);
    } catch (const std::exception& error) {
      return grpc::Status(grpc::StatusCode::INTERNAL, error.what());
    }
  }

  grpc::Status GetTaskPushNotificationConfig(
      grpc::ServerContext* context, const ::a2a::v1::GetTaskPushNotificationConfigRequest* request,
      ::a2a::v1::TaskPushNotificationConfig* response) override {
    try {
      ServerCallContext call = FromGrpc(context);
      Require(call, kProtocolVersion03);
      *response = AsV03<::a2a::v1::TaskPushNotificationConfig>(runtime_.GetPush(
          AsV1<lf::a2a::v1::GetTaskPushNotificationConfigRequest>(*request, "GetTaskPushNotificationConfig"), call));
      return grpc::Status::OK;
    } catch (const A2AError& error) {
      return AsStatus(error);
    } catch (const std::exception& error) {
      return grpc::Status(grpc::StatusCode::INTERNAL, error.what());
    }
  }

  grpc::Status ListTaskPushNotificationConfig(
      grpc::ServerContext* context, const ::a2a::v1::ListTaskPushNotificationConfigRequest* request,
      ::a2a::v1::ListTaskPushNotificationConfigResponse* response) override {
    try {
      ServerCallContext call = FromGrpc(context);
      Require(call, kProtocolVersion03);
      auto listed = runtime_.ListPush(
          AsV1<lf::a2a::v1::ListTaskPushNotificationConfigsRequest>(*request, "ListTaskPushNotificationConfigs"),
          call);
      for (const auto& config : listed.configs()) {
        *response->add_configs() = AsV03<::a2a::v1::TaskPushNotificationConfig>(config);
      }
      return grpc::Status::OK;
    } catch (const A2AError& error) {
      return AsStatus(error);
    } catch (const std::exception& error) {
      return grpc::Status(grpc::StatusCode::INTERNAL, error.what());
    }
  }

  grpc::Status DeleteTaskPushNotificationConfig(
      grpc::ServerContext* context, const ::a2a::v1::DeleteTaskPushNotificationConfigRequest* request,
      google::protobuf::Empty*) override {
    try {
      ServerCallContext call = FromGrpc(context);
      Require(call, kProtocolVersion03);
      runtime_.DeletePush(
          AsV1<lf::a2a::v1::DeleteTaskPushNotificationConfigRequest>(*request, "DeleteTaskPushNotificationConfig"),
          call);
      return grpc::Status::OK;
    } catch (const A2AError& error) {
      return AsStatus(error);
    } catch (const std::exception& error) {
      return grpc::Status(grpc::StatusCode::INTERNAL, error.what());
    }
  }

 private:
  Runtime& runtime_;
};

struct GrpcFront::Impl {
  Runtime* runtime = nullptr;
  ServerConfig config;
  std::unique_ptr<V1Service> v1;
  std::unique_ptr<V03Service> v03;
  std::unique_ptr<grpc::Server> server;
  std::thread thread;
  int bound_port = 0;
};

GrpcFront::GrpcFront(Runtime& runtime, ServerConfig config) : impl_(std::make_unique<Impl>()) {
  impl_->runtime = &runtime;
  impl_->config = std::move(config);
  impl_->v1 = std::make_unique<V1Service>(runtime);
  if (impl_->config.enable_v03) impl_->v03 = std::make_unique<V03Service>(runtime);
}

GrpcFront::~GrpcFront() { Stop(); }

void GrpcFront::Start() {
  grpc::ServerBuilder builder;
  builder.AddListeningPort(impl_->config.grpc_host + ":" + std::to_string(impl_->config.grpc_port),
                           grpc::InsecureServerCredentials(), &impl_->bound_port);
  builder.RegisterService(impl_->v1.get());
  if (impl_->v03) builder.RegisterService(impl_->v03.get());
  impl_->server = builder.BuildAndStart();
  if (!impl_->server) throw InternalError("failed to start gRPC server");
  impl_->thread = std::thread([this] { impl_->server->Wait(); });
}

void GrpcFront::Stop() {
  if (!impl_ || !impl_->server) return;
  impl_->server->Shutdown();
  if (impl_->thread.joinable()) impl_->thread.join();
  impl_->server.reset();
}

int GrpcFront::port() const { return impl_ ? impl_->bound_port : 0; }

}  // namespace a2a
