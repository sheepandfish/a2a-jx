#pragma once

#include <string>

namespace a2a {

bool IsV03Method(const std::string& method);
std::string V03MethodToV1(const std::string& method);
std::string V1MethodToV03(const std::string& method);
bool V03MethodStreams(const std::string& method);

// `params_json` is the JSON-RPC params object, or a v0.3 proto JSON request.
std::string V03ParamsToV1Json(const std::string& v1_method, const std::string& params_json);
std::string V1RequestToV03Params(const std::string& v1_method, const std::string& request_json);
std::string V1RequestToV03ProtoJson(const std::string& request_json);
std::string V1ResultToV03JsonRpc(const std::string& v03_method, const std::string& v1_json);
std::string V03JsonRpcResultToV1(const std::string& v1_method, const std::string& result_json);
std::string V1ResultToV03ProtoJson(const std::string& v1_json);

}  // namespace a2a
