// MIT License © 2025 Binary Dice Games
/**
 * @file serializer.cpp
 * @brief The built-in RMI serializers.
 */
#include "src/rmi/shared/serializer.hpp"

namespace bdg::bison::rmi::shared {

message bison_serializer::pack(envelope env) const {
  return env.encode();
}

envelope bison_serializer::unpack(const bison::buffer& bytes) const {
  return envelope::decode(bytes);
}

message null_serializer::pack(envelope env) const {
  env.detach();
  return env;
}

serializer_ptr default_serializer() {
  static const serializer_ptr instance = std::make_shared<bison_serializer>();
  return instance;
}

envelope to_envelope(const serializer_iface& serializer, message msg) {
  if (auto* env = std::get_if<envelope>(&msg))
    return std::move(*env);
  return serializer.unpack(std::get<bison::buffer>(msg));
}

} // namespace bdg::bison::rmi::shared
