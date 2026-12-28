// MIT License © 2025 Binary Dice Games
// Permission is hereby granted, free of charge, to use, copy, modify, and
// distribute this file. See the LICENSE file or
// https://opensource.org/licenses/MIT for details.

/**
 * @file bison_object.hpp
 * @brief Core object model: `attribute`, `field`, and `dynamic`.
 *
 * This header defines the three central building blocks of the Bison runtime:
 * - `attribute` – abstract tag type for optional per-field metadata.
 * - `field` – a typed variant value with optional attributes and type-checked
 *   assignment semantics.
 * - `dynamic` – a runtime object with named/indexed fields, method dispatch,
 *   and prototype-chain inheritance via a namespace-partitioned class registry.
 *
 * Serialization method bodies for `field` and `dynamic` are inlined here
 * because they reference the serializer types defined in
 * `bison_serialization.hpp`.
 */

#pragma once

#include "src/bison/bison_common.hpp"
#include "src/bison/bison_serialization.hpp"
#include "src/bison/bison_sync.hpp"

namespace bdg::bison {

/**
 * @brief Abstract base class for optional per-field metadata tags.
 *
 * Derive from `attribute` to attach arbitrary, non-serialised metadata to a
 * `field`.  Instances are always managed through `std::shared_ptr<const
 * attribute>` and are retrieved via `field::findAttribute<T>()`.
 */
class attribute {
 public:
  virtual ~attribute() = default;
};

/**
 * @brief Factory helper that constructs a heap-allocated `attribute` subtype.
 *
 * @tparam T     A type derived from `attribute`.
 * @tparam Args  Constructor argument types forwarded to `T`.
 * @param  args  Constructor arguments.
 * @return `std::shared_ptr<const attribute>` owning the new instance.
 */
template <typename T, typename... Args>
std::shared_ptr<const attribute> attr(Args&&... args) {
  static_assert(std::is_base_of_v<attribute, T>, "T must derive from attribute");
  return std::make_shared<T>(std::forward<Args>(args)...);
}

// ── Built-in attribute types ──────────────────────────────────────────────────

/** @brief Human-readable display name for a field or class. */
class DisplayName : public attribute {
 public:
  explicit DisplayName(std::string name) : name_(std::move(name)) {}
  const std::string& name() const {
    return name_;
  }

 private:
  std::string name_;
};

/** @brief Human-readable description for a field or class. */
class Description : public attribute {
 public:
  explicit Description(std::string text) : text_(std::move(text)) {}
  const std::string& text() const {
    return text_;
  }

 private:
  std::string text_;
};

/** @brief Logical category grouping for a field or class. */
class Category : public attribute {
 public:
  explicit Category(std::string name) : name_(std::move(name)) {}
  const std::string& name() const {
    return name_;
  }

 private:
  std::string name_;
};

/**
 * @brief Marks a field or class as obsolete with an optional explanatory
 *        message.
 */
class Obsolete : public attribute {
 public:
  explicit Obsolete(std::string message = {}) : message_(std::move(message)) {}
  const std::string& message() const {
    return message_;
  }

 private:
  std::string message_;
};

/** @brief Marks a field as required (must hold a non-empty value). */
class Required : public attribute {
 public:
  Required() = default;
};

/**
 * @brief Inclusive [min, max] range hint for a numeric field.
 *
 * Consumers (e.g. property editors, validation layers) may use this to clamp
 * input or render an appropriate widget.  This is advisory only — the runtime
 * does not enforce the range.
 */
class Range : public attribute {
 public:
  Range(double min, double max) : min_(min), max_(max) {}
  double min() const {
    return min_;
  }
  double max() const {
    return max_;
  }

 private:
  double min_;
  double max_;
};

/**
 * @brief Increment step hint for a numeric field.
 *
 * Advisory increment used by property editors and slider widgets.  Does not
 * affect serialisation or runtime assignment.
 */
class Step : public attribute {
 public:
  explicit Step(double step) : step_(step) {}
  double step() const {
    return step_;
  }

 private:
  double step_;
};

/**
 * @brief Bitmask flags attribute: maps symbolic names to `int32_t` bit values.
 *
 * Attaching this to an `int32_t` field enables two coercions:
 *  - **Write**: assigning a `std::string` like `"FlagA | FlagB"` OR-combines
 *    the matched bit values and stores the result as `int32_t`.  Raw numeric
 *    strings (`"16"`) are also accepted and parsed via `std::stoi`.  Unknown
 *    tokens are silently skipped.
 *  - **Read**: `field::get_as<std::string>()` decomposes the stored integer
 *    into its constituent flag names joined by `" | "`, falling back to
 *    `std::to_string` for any bits not covered by a named entry.
 *
 * Entries are evaluated in declaration order; list individual single-bit flags
 * before composite aliases so that `format()` prefers the fine-grained names.
 */
class EnumFlags : public attribute {
 public:
  using entry = std::pair<std::string, int32_t>;
  using table = std::vector<entry>;

  explicit EnumFlags(table values) : values_(std::move(values)) {}

  /** @brief The registered name/value table, in declaration order. */
  const table& entries() const {
    return values_;
  }

  /** @brief Parse `"FlagA | FlagB"` → `int32_t` (OR-combines matched values). */
  int32_t parse(const std::string& s) const {
    int32_t result = 0;
    std::string::size_type start = 0;
    while (true) {
      auto end = s.find('|', start);
      std::string tok = (end == std::string::npos) ? s.substr(start) : s.substr(start, end - start);
      auto ts = tok.find_first_not_of(" \t");
      auto te = tok.find_last_not_of(" \t");
      if (ts != std::string::npos) {
        tok = tok.substr(ts, te - ts + 1);
        bool found = false;
        for (const auto& [name, val] : values_) {
          if (name == tok) {
            result |= val;
            found = true;
            break;
          }
        }
        if (!found) {
          try {
            result |= std::stoi(tok);
          } catch (...) {
          }
        }
      }
      if (end == std::string::npos)
        break;
      start = end + 1;
    }
    return result;
  }

  /** @brief Format `int32_t` → `"FlagA | FlagB"` (set bits, in entry order). */
  std::string format(int32_t v) const {
    std::string out;
    int32_t remaining = v;
    for (const auto& [name, val] : values_) {
      if (val != 0 && (remaining & val) == val) {
        if (!out.empty())
          out += " | ";
        out += name;
        remaining &= ~val;
      }
    }
    if (remaining != 0) {
      if (!out.empty())
        out += " | ";
      out += std::to_string(remaining);
    }
    if (out.empty())
      out = std::to_string(v);
    return out;
  }

 private:
  std::vector<entry> values_;
};

/**
 * @brief Discrete enum attribute: maps symbolic names to mutually exclusive
 *        `int32_t` values.
 *
 * Like `EnumFlags` but for non-bitmask enumerations (e.g. direction, alignment).
 * `parse()` looks up the single matching name (no OR-combining); `format()`
 * does an exact reverse lookup.
 */
class Enum : public attribute {
 public:
  using entry = std::pair<std::string, int32_t>;
  using table = std::vector<entry>;

  explicit Enum(table values) : values_(std::move(values)) {}

  /** @brief The registered name/value table, in declaration order. */
  const table& entries() const {
    return values_;
  }

  /** @brief Parse a single enum name → `int32_t`, or `std::stoi` fallback. */
  int32_t parse(const std::string& s) const {
    auto ts = s.find_first_not_of(" \t");
    auto te = s.find_last_not_of(" \t");
    std::string tok = (ts == std::string::npos) ? s : s.substr(ts, te - ts + 1);
    for (const auto& [name, val] : values_) {
      if (name == tok)
        return val;
    }
    return std::stoi(tok);
  }

  /** @brief Format `int32_t` → enum name, or `std::to_string` fallback. */
  std::string format(int32_t v) const {
    for (const auto& [name, val] : values_) {
      if (val == v)
        return name;
    }
    return std::to_string(v);
  }

 private:
  std::vector<entry> values_;
};

/**
 * @brief Marks a field as excluded from generic reflection-driven UIs
 *        (property inspectors, auto-generated forms, ...).
 *
 * Advisory only, like `Range`/`Step` — a consumer that walks a class's
 * fields to build a UI decides for itself whether to honor this; nothing
 * in bison enforces it. Typically used for structural fields (e.g. a
 * child-object container) that a generic field editor should not attempt
 * to render as a plain value.
 */
class Hidden : public attribute {
 public:
  Hidden() = default;
};

/**
 * @brief Explicit ascending sort priority for a field or class in
 *        reflection-driven UIs.
 *
 * Advisory only. Consumers that list fields/classes in declaration order
 * by default may instead sort ascending by `priority()`, placing
 * unannotated fields after annotated ones (or interleaved by their
 * fallback order) at the consumer's discretion.
 */
class Order : public attribute {
 public:
  explicit Order(int32_t priority) : priority_(priority) {}
  int32_t priority() const {
    return priority_;
  }

 private:
  int32_t priority_;
};

/**
 * @brief Marks a `std::vector<float>` field (size 3 or 4) as an RGB/RGBA
 *        color, hinting that a property editor should render it with a
 *        color swatch/picker rather than as raw numeric components.
 *
 * Advisory only; does not affect serialization or runtime assignment.
 */
class ColorField : public attribute {
 public:
  ColorField() = default;
};

/**
 * @brief Marks a `std::string` field as multi-line, hinting that a
 *        property editor should use a multi-line text box instead of a
 *        single-line one.
 *
 * Advisory only.
 */
class Multiline : public attribute {
 public:
  explicit Multiline(int32_t lines = 4) : lines_(lines) {}
  int32_t lines() const {
    return lines_;
  }

 private:
  int32_t lines_;
};

/**
 * @brief Marks a `dynamic_ptr` field as accepting drag-and-drop of a given
 *        type, hinting that a property editor should render it as a drop
 *        target instead of a read-only reference display.
 *
 * @p drop_type is an application-defined string (e.g. a UI framework's own
 * generic drag/drop primitive matches it against the dragged payload's own
 * type). Advisory only; bison itself does not interpret it.
 */
class DropTarget : public attribute {
 public:
  explicit DropTarget(std::string drop_type) : drop_type_(std::move(drop_type)) {}
  const std::string& drop_type() const {
    return drop_type_;
  }

 private:
  std::string drop_type_;
};

/**
 * @brief A typed variant value with optional metadata attributes.
 *
 * `field` extends `field_base` (a `std::variant`) and enforces *stable-type*
 * semantics: once a field is assigned a non-empty value its type is fixed and
 * cannot be changed to a different alternative.  Attempting to assign a
 * mismatched type throws `std::runtime_error`.
 *
 * Attributes (see `attribute`) can be attached at construction time for
 * out-of-band metadata; they are never serialised.
 */
class field : public field_base {
 public:
  friend class dynamic;

  /**
   * @brief Coerce an arbitrary value to the canonical `field_base` alternative.
   *
   * Raw `char*` / `const char*` are promoted to `std::string`;
   * `std::shared_ptr<dynamic>` is wrapped in `dynamic_ptr`.  All other types
   * are forwarded unchanged.
   *
   * @tparam T  Source value type.
   * @param  value  Value to coerce.
   * @return The coerced value in its canonical field type.
   */
  template <typename T>
  static auto to_field_value(T&& value) {
    using value_type = std::decay_t<T>;
    if constexpr (std::is_same_v<value_type, char*> || std::is_same_v<value_type, const char*>) {
      return std::string(value);
    } else if constexpr (std::is_same_v<value_type, std::shared_ptr<dynamic>>) {
      return dynamic_ptr(std::forward<T>(value));
    } else if constexpr (
        std::is_constructible_v<std::shared_ptr<dynamic>, value_type> &&
        !std::is_same_v<value_type, std::shared_ptr<dynamic>>) {
      // shared_ptr<T> where T derives from dynamic (e.g. a typed ui subclass).
      // Upcast to dynamic_ptr so the field stores the canonical pointer type.
      return dynamic_ptr(std::forward<T>(value));
    } else {
      return std::forward<T>(value);
    }
  }

  /** @brief Construct an empty (monostate) field. */
  field() : field_base(std::monostate{}) {}

  /**
   * @brief Construct a field with a value and optional attributes.
   *
   * @tparam T      Value type (coerced via `to_field_value`).
   * @tparam Attrs  Attribute types (`std::shared_ptr<const attribute>`).
   * @param  value  Initial value.
   * @param  attrs  Zero or more attributes to attach.
   */
  template <typename T, typename... Attrs>
  field(T value, Attrs&&... attrs)
      : field_base(to_field_value(std::forward<T>(value))), attributes_{std::forward<Attrs>(attrs)...} {}

  /** @brief Implicit conversion to `dynamic_ptr`; equivalent to `as<dynamic_ptr>()`.
   *  @throws std::runtime_error if the active alternative is not `dynamic_ptr`. */
  operator dynamic_ptr() const {
    return as<dynamic_ptr>();
  }

  /**
   * @brief Cross-type conversion to `std::string`.
   *
   * Numeric types are converted via `std::to_string`; `bool` gives `"true"` or
   * `"false"`.  Throws `std::runtime_error` for incompatible types (e.g.
   * `dynamic_ptr`).
   */
  operator std::string() const {
    return cast_value<std::string>(static_cast<const field_base&>(*this));
  }

  /** @brief Direct const reference to the stored `std::string` value.
   *  @throws std::runtime_error if the active alternative is not `std::string`. */
  operator const std::string&() const {
    return as<std::string>();
  }

  /**
   * @brief Generic cross-type conversion to @p T via `cast_value`.
   *
   * Performs numeric casts, arithmetic↔string conversions, and exact-type
   * returns.  Throws `std::runtime_error` for incompatible conversions.
   *
   * @tparam T  Target type.
   */
  template <typename T>
  operator T() const {
    return cast_value<T>(static_cast<const field_base&>(*this));
  }

  /**
   * @brief Type-safe assignment; throws `std::runtime_error` on type mismatch.
   *
   * If the field is currently empty (monostate) any type is accepted.
   * Otherwise the new value must be the same alternative as the current one.
   *
   * @tparam T  Type of the new value.
   * @param  value  New value to assign.
   * @return Reference to `*this`.
   */
  template <typename T>
  field& operator=(const T& value) {
    auto v = to_field_value(value);
    using value_type = decltype(v);
    if (std::holds_alternative<std::monostate>(static_cast<const field_base&>(*this))) {
      field_base::operator=(v);
    } else if (!std::holds_alternative<value_type>(static_cast<const field_base&>(*this))) {
      if constexpr (std::is_same_v<value_type, std::string>) {
        if (is<int32_t>()) {
          if (const auto* ef = findAttribute<EnumFlags>()) {
            field_base::operator=(ef->parse(v));
            return *this;
          }
          if (const auto* e = findAttribute<Enum>()) {
            field_base::operator=(e->parse(v));
            return *this;
          }
        }
      }
      throw std::runtime_error("Invalid type");
    } else {
      field_base::operator=(v);
    }
    return *this;
  }

  /**
   * @brief Check whether the field currently holds a value of type @p T.
   *
   * @tparam T  Alternative type to test.
   * @return `true` if the active alternative is `T`.
   */
  template <typename T>
  bool is() const {
    return std::holds_alternative<T>(static_cast<const field_base&>(*this));
  }

  /**
   * @brief Convert the field value to @p T, casting between compatible types.
   *
   * Unlike `as<T>()`, this method performs cross-type conversions:
   * numeric types cast to one another via `static_cast`, arithmetic types
   * convert to `std::string` via `std::to_string` (bools give `"true"` /
   * `"false"`), and strings parse to numeric types via `std::stoi` /
   * `std::stof`.  Throws `std::runtime_error` for incompatible conversions
   * and re-throws `std::invalid_argument` / `std::out_of_range` from
   * string-to-numeric parsing.
   *
   * @tparam T  Target type.
   * @return Value converted to @p T.
   */
  template <typename T>
  T get_as() const {
    if constexpr (std::is_same_v<T, std::string>) {
      if (is<int32_t>()) {
        const int32_t raw = std::get<int32_t>(static_cast<const field_base&>(*this));
        if (const auto* ef = findAttribute<EnumFlags>())
          return ef->format(raw);
        if (const auto* e = findAttribute<Enum>())
          return e->format(raw);
      }
    }
    return cast_value<T>(static_cast<const field_base&>(*this));
  }

  /**
   * @brief Return a mutable reference to the value as type @p T.
   *
   * If the field is empty it is default-initialised to `T{}` first.
   * Throws `std::runtime_error` if the active alternative is not @p T.
   *
   * A default-argument overload (`T def = T{}`) used to serve both the
   * "no default" and "explicit default" callers, but C++ evaluates a
   * default argument at *every* call site regardless of whether the
   * function body ends up using it -- for a `T` with a non-trivial default
   * constructor (e.g. `dynamic_ptr`, which heap-allocates a fresh `dynamic`)
   * that cost was paid on every single call, including the overwhelmingly
   * common case where the field already holds a value and `def` is
   * discarded unused. Split into this zero-arg overload, which only
   * constructs `T{}` inside the branch that actually needs it, and the
   * explicit-default overload below for callers who want a specific
   * fallback value.
   *
   * @tparam T  Requested alternative type.
   * @return Mutable reference to the stored `T` value.
   */
  template <typename T>
  T& as() {
    if (std::holds_alternative<std::monostate>(static_cast<const field_base&>(*this))) {
      static_cast<field_base&>(*this) = T{};
    } else if (!std::holds_alternative<T>(static_cast<const field_base&>(*this))) {
      throw std::runtime_error("Invalid type");
    }
    return std::get<T>(static_cast<field_base&>(*this));
  }

  /**
   * @brief Return a mutable reference to the value as type @p T, seeding an
   *        empty field with @p def instead of `T{}`.
   *
   * Throws `std::runtime_error` if the active alternative is not @p T.
   *
   * @tparam T    Requested alternative type.
   * @param  def  Default value used to initialise an empty field.
   * @return Mutable reference to the stored `T` value.
   */
  template <typename T>
  T& as(T def) {
    if (std::holds_alternative<std::monostate>(static_cast<const field_base&>(*this))) {
      static_cast<field_base&>(*this) = std::move(def);
    } else if (!std::holds_alternative<T>(static_cast<const field_base&>(*this))) {
      throw std::runtime_error("Invalid type");
    }
    return std::get<T>(static_cast<field_base&>(*this));
  }

  /**
   * @brief Return a const reference to the value as type @p T.
   *
   * Throws `std::runtime_error` if the active alternative is not @p T.
   *
   * @tparam T  Requested alternative type.
   * @return Const reference to the stored `T` value.
   */
  template <typename T>
  const T& as() const {
    if (!std::holds_alternative<T>(static_cast<const field_base&>(*this))) {
      throw std::runtime_error("Invalid type");
    }
    return std::get<T>(static_cast<const field_base&>(*this));
  }

  /**
   * @brief Return a pointer to the stored value if it holds type @p T.
   *
   * Analogous to `std::get_if`: returns a non-null pointer only when the
   * active alternative is exactly @p T; returns `nullptr` otherwise.
   * Never throws.
   *
   * @tparam T  Requested alternative type.
   * @return Pointer to the stored @p T value, or `nullptr`.
   */
  template <typename T>
  T* get() {
    return std::get_if<T>(static_cast<field_base*>(this));
  }

  /** @brief Const overload of `get<T>()`. */
  template <typename T>
  const T* get() const {
    return std::get_if<T>(static_cast<const field_base*>(this));
  }

  /**
   * @brief Compile-time index of type @p T within `field_base`.
   *
   * @tparam T      Alternative type to locate.
   * @tparam index  Internal recursion parameter; callers should omit it.
   * @return Zero-based variant index, or `std::variant_size_v<field_base>` if
   *         @p T is not an alternative.
   */
  template <typename T, std::size_t index = 0>
  constexpr static std::size_t index_of() {
    if constexpr (index == std::variant_size_v<field_base>) {
      return index;
    } else if constexpr (std::is_same_v<std::variant_alternative_t<index, field_base>, T>) {
      return index;
    } else {
      return index_of<T, index + 1>();
    }
  }

  /**
   * @brief One-byte serialisation tag for alternative type @p T.
   *
   * This is the value written to the wire stream to identify the type of a
   * serialised field.  Asserts at compile time that the index fits in a
   * `unsigned char`.
   *
   * @tparam T  Alternative type.
   * @return Serialisation tag byte.
   */
  template <typename T>
  constexpr static unsigned char tag_of() {
    constexpr std::size_t idx = index_of<T>();
    static_assert(idx < 256, "field_base alternative count exceeds tag range");
    return static_cast<unsigned char>(idx);
  }

  /**
   * @brief Find and return a pointer to the first attached attribute of
   *        type @p T, or `nullptr` if none is present.
   *
   * @tparam T  A type derived from `attribute`.
   * @return Const pointer to the attribute, or `nullptr`.
   */
  template <typename T>
  const T* findAttribute() const {
    static_assert(std::is_base_of_v<attribute, T>, "T must derive from attribute");
    for (const auto& attr_ptr : attributes_) {
      if (const T* result = dynamic_cast<const T*>(attr_ptr.get())) {
        return result;
      }
    }
    return nullptr;
  }

  /** @brief Attach an additional attribute to this field. */
  void addAttribute(std::shared_ptr<const attribute> a) {
    attributes_.push_back(std::move(a));
  }

  inline void serialize(stream_serializer& out) const;
  inline void serialize(buffer_serializer& out) const;
  inline static field deserialize(stream_deserializer& in);
  inline static field deserialize(buffer_deserializer& in);

 private:
  // ── Cross-type cast helper ──────────────────────────────────────────────
  template <typename To>
  static To cast_value(const field_base& base) {
    return std::visit(
        [](const auto& v) -> To {
          using From = std::decay_t<decltype(v)>;
          if constexpr (std::is_same_v<From, To>) {
            return v;
          } else if constexpr (std::is_same_v<From, std::monostate>) {
            throw std::runtime_error("Field is empty");
          } else if constexpr (std::is_arithmetic_v<From> && std::is_arithmetic_v<To>) {
            return static_cast<To>(v);
          } else if constexpr (std::is_same_v<To, std::string>) {
            if constexpr (std::is_same_v<From, bool>)
              return v ? "true" : "false";
            else if constexpr (std::is_arithmetic_v<From>)
              return std::to_string(v);
            else
              throw std::runtime_error("Incompatible types");
          } else if constexpr (std::is_same_v<From, std::string>) {
            if constexpr (std::is_integral_v<To>)
              return static_cast<To>(std::stoi(v));
            else if constexpr (std::is_floating_point_v<To>)
              return static_cast<To>(std::stof(v));
            else
              throw std::runtime_error("Incompatible types");
          } else {
            throw std::runtime_error("Incompatible types");
          }
        },
        base);
  }

  mutable std::vector<std::shared_ptr<const attribute>> attributes_;
};

/**
 * @brief A callable method with optional attribute annotations.
 *
 * Parallel to `field` for named callable members on a `dynamic` object.
 * Holds a `method_fn` plus zero or more `attribute` tags that describe
 * the method's purpose, category, and lifecycle state.
 *
 * `call()` is declared here and defined after `dynamic` to avoid a
 * forward-declaration issue with the return type.
 */
class method {
 public:
  friend class dynamic;

  /**
   * @brief Construct a method with a callable and zero or more attribute args.
   *
   * @tparam Attrs  Zero or more `std::shared_ptr<const attribute>` values.
   * @param  fn     Method implementation callable.
   * @param  attrs  Attribute annotations forwarded into the internal vector.
   */
  template <
      typename... Attrs,
      std::enable_if_t<(... && std::is_convertible_v<std::decay_t<Attrs>, std::shared_ptr<const attribute>>), int> = 0>
  explicit method(method_fn fn, Attrs&&... attrs) : fn_(std::move(fn)), attrs_{std::forward<Attrs>(attrs)...} {}

  /**
   * @brief Construct a method with a callable and a pre-built attribute vector.
   *
   * @param fn     Method implementation callable.
   * @param attrs  Attribute vector (moved in).
   */
  method(method_fn fn, std::vector<std::shared_ptr<const attribute>> attrs)
      : fn_(std::move(fn)), attrs_(std::move(attrs)) {}

  /**
   * @brief Construct a method with input/output param specs and attribute args.
   *
   * @tparam Attrs   Zero or more `std::shared_ptr<const attribute>` values.
   * @param  fn      Method implementation callable.
   * @param  input   Annotated dynamic describing input parameter fields.
   * @param  output  Annotated dynamic describing output parameter fields.
   * @param  attrs   Attribute annotations for the method itself.
   */
  template <typename... Attrs>
  method(method_fn fn, dynamic_ptr input, dynamic_ptr output, Attrs&&... attrs)
      : fn_(std::move(fn)),
        input_(std::move(input)),
        output_(std::move(output)),
        attrs_{std::forward<Attrs>(attrs)...} {}

  /** @brief Return input parameter spec, or nullptr if none was registered. */
  const dynamic* inputSpec() const {
    return input_.get();
  }

  /** @brief Return output parameter spec, or nullptr if none was registered. */
  const dynamic* outputSpec() const {
    return output_.get();
  }

  /**
   * @brief Invoke this method.
   *
   * @param self    Mutable reference to the calling object.
   * @param params  Read-only argument object.
   * @return The `dynamic` value returned by the implementation.
   */
  dynamic call(dynamic& self, const dynamic& params) const;

  /**
   * @brief Find and return a pointer to the first attached attribute of type
   *        @p T, or `nullptr` if none is present.
   *
   * @tparam T  A type derived from `attribute`.
   * @return Const pointer to the attribute, or `nullptr`.
   */
  template <typename T>
  const T* findAttribute() const {
    static_assert(std::is_base_of_v<attribute, T>, "T must derive from attribute");
    for (const auto& a : attrs_)
      if (const T* p = dynamic_cast<const T*>(a.get()))
        return p;
    return nullptr;
  }

  /** @brief Attach an additional attribute to this method. */
  void addAttribute(std::shared_ptr<const attribute> a) {
    attrs_.push_back(std::move(a));
  }

 private:
  method_fn fn_;
  dynamic_ptr input_;
  dynamic_ptr output_;
  std::vector<std::shared_ptr<const attribute>> attrs_;
};

namespace detail {

/**
 * @brief Where an object's fields are: a small open-addressing hash table from
 *        key to field address, or to "confirmed missing".
 *
 * One block of memory for all entries, so an object with a few dozen fields
 * costs a few allocations, not one per field. `forget()` frees the slot of an
 * erased field, so an object whose keys come and go does not grow the table.
 */
class field_index {
 public:
  /// What is known about a key.
  enum class state : std::uint8_t { unknown, missing, present };

  /// @brief Look up @p key; @p f is set when the result is `state::present`.
  state find(key_t key, field*& f) const {
    if (slots_.empty())
      return state::unknown;
    const slot& s = slots_[locate(key)];
    if (s.known == state::present)
      f = s.address;
    return s.known;
  }

  /// @brief Record the address of @p key, or with nullptr that it is missing.
  /// @return What was known about it before.
  state set(key_t key, field* f) {
    if (slots_.empty())
      slots_.resize(kInitialSlots);
    std::size_t i = locate(key);
    if (!slots_[i].used) {
      if ((size_ + 1) * 4 > slots_.size() * 3) { // at most 3/4 full
        grow();
        i = locate(key);
      }
      slots_[i].used = true;
      slots_[i].key = key.id;
      ++size_;
    }
    slot& s = slots_[i];
    const state before = s.known;
    s.address = f;
    s.known = f ? state::present : state::missing;
    return before;
  }

  /// @brief Remove the entry of @p key if it is present; a confirmed miss
  ///        stays.
  void forget(key_t key) {
    if (slots_.empty())
      return;
    std::size_t hole = locate(key);
    if (slots_[hole].known != state::present)
      return;
    // Linear probing without tombstones: move back every later entry of the
    // run that could no longer be reached past the hole.
    const std::size_t mask = slots_.size() - 1;
    for (std::size_t i = (hole + 1) & mask; slots_[i].used; i = (i + 1) & mask) {
      const std::size_t home = slots_[i].key & mask;
      if (((i - home) & mask) >= ((i - hole) & mask)) {
        slots_[hole] = slots_[i];
        hole = i;
      }
    }
    slots_[hole] = slot{};
    --size_;
  }

  /// @brief Number of slots allocated; for tests.
  std::size_t capacity() const {
    return slots_.size();
  }

  void clear() {
    slots_.clear();
    size_ = 0;
  }

 private:
  struct slot {
    field* address = nullptr;
    hash_t key = 0;
    bool used = false;
    state known = state::unknown;
  };

  static constexpr std::size_t kInitialSlots = 8; ///< A power of two, as is every size.

  /// @brief Slot of @p key, or the free one where it belongs.
  std::size_t locate(key_t key) const {
    const std::size_t mask = slots_.size() - 1;
    std::size_t i = key.id & mask; // names are hashes and indices are consecutive already
    while (slots_[i].used && slots_[i].key != key.id)
      i = (i + 1) & mask;
    return i;
  }

  void grow() {
    std::vector<slot> old(slots_.size() * 2);
    old.swap(slots_);
    for (const slot& s : old)
      if (s.used)
        slots_[locate(key_t{s.key})] = s;
  }

  std::vector<slot> slots_;
  std::size_t size_ = 0;
};

} // namespace detail

/**
 * @brief Remembers where one named field of one object is, or that the object
 *        has no such field.
 *
 * For code that reads the same field of an object over and over: keep one
 * `field_cache` per field next to the object (usually as a `mutable` member of
 * a `dynamic` subclass) and read through `dynamic::findField(key_t,
 * field_cache&)`. A lookup then costs a load and a compare instead of a hash
 * lookup, for a missing (optional) field as well.
 *
 * Never needs to be invalidated by hand: a found field is read through its
 * address, which is stable, so its current value is always seen; a missing
 * field is searched again once the object may have gained it.
 *
 * Only for named keys: `dynamic::erase()` and `dynamic::clear()` remove
 * numeric ones. Belongs to one key of one object, so a copied or moved cache
 * starts out empty.
 */
class field_cache {
 public:
  field_cache() = default;
  field_cache(const field_cache&) noexcept {}
  field_cache& operator=(const field_cache&) noexcept {
    state_ = 0;
    return *this;
  }

 private:
  friend class dynamic;

  /// `revision` of a missing field, told from an address by the lowest bit.
  static std::uintptr_t missing(std::uintptr_t revision) {
    return (revision << 1) | 1u;
  }

  /// 0 = not looked up; even = the field's address; odd = `missing()`.
  std::uintptr_t state_ = 0;
};

/**
 * @brief Runtime dynamic object with named/indexed fields and method dispatch.
 *
 * A `dynamic` is a map of `key_t → field` entries plus an optional map of
 * named methods.  Three reserved field keys carry identity metadata:
 * - `CLASS` (`"__class"`) – hash of the object's registered class name.
 * - `PARENT` (`"__parent"`) – hash of the parent class name (set by
 *   `addClass`).
 * - `NAMESPACE` (`"__namespace"`) – hash of the namespace the class was
 *   registered in (set automatically by `addClass`; `0U` = global namespace).
 *
 * ### Namespaces
 * Classes are registered in namespaces via `addClass(ns, klass, parent)`.
 * Each namespace is an independent `collection` (class-name → prototype map)
 * inside a process-wide `namespace_map`.  The same class name may exist in
 * multiple namespaces without collision.  When performing field / method /
 * class lookups, the library reads the `__namespace` field of the instance to
 * select the correct collection. If `__namespace` is absent, the global
 * namespace (`0U`) is used and cached in `__namespace`.
 *
 * ### Inheritance
 * Field and method lookups walk the prototype chain stored in the namespace's
 * collection (see `getRegistry()`).  On the first inherited read the resolved
 * value is cached into the instance's own `fields_` map so that subsequent
 * accesses are O(1).
 *
 * ### Numeric vs named indices
 * Numeric indices (0, 1, 2, …) are stored as plain `hash_t` values below
 * `0x80000000`.  Hashed names always have the MSB set.  Both share the same
 * `fields_` map, so an object can behave as both a named record and a sequence
 * simultaneously.
 *
 * ### Thread safety
 * The global namespace registry is protected by a `shared_mutex`.  Mutations
 * to a single instance are **not** thread-safe; callers must synchronise
 * external concurrent access.
 */
class dynamic {
 public:
  friend class field;
  friend class dynamic_ptr;

  static inline constexpr hash_t CLASS = "__class"_key; /**< Reserved: class name hash. */
  static inline constexpr hash_t PARENT = "__parent"_key; /**< Reserved: parent class hash. */
  static inline constexpr hash_t NAMESPACE = "__namespace"_key; /**< Reserved: namespace hash (0 = global). */

  /**
   * @brief Reserved method key: catch-all invoked when a named method is not
   * found on an object.
   *
   * Receives `{ "__name"_key: requested_name, "__params"_key: original_params
   * }`.  If present, the fallback is called instead of throwing
   * `"Method not found"`.  Bridge proxy objects register this to forward
   * arbitrary method calls upstream without enumerating method names.
   */
  static inline constexpr hash_t CALL_FALLBACK = "__callFallback"_key;

  /**
   * @brief Construct a dynamic object with an optional class and initial
   * fields.
   *
   * @param klass     Hash of the class name; `0` for an anonymous object.
   * @param fields    Initial field map (moved in).
   * @param userdata  Optional application-defined userdata payload.
   */
  dynamic(key_t klass = 0U, std::map<key_t, field>&& fields = {}, std::shared_ptr<userdata> userdata = nullptr)
      : fields_(std::move(fields)), userdata_(userdata) {
    fields_[CLASS] = klass;
  }

  /**
   * @brief Copy-construct a deep-enough copy of @p that.
   *
   * Plain fields copy by value as usual, but a `dynamic_ptr`-valued field is
   * cloned (`clone_ptr()`) rather than aliased -- otherwise the copy would
   * share live, mutable nested objects with @p that, exactly the aliasing
   * bug `findField()`'s inherited-default caching had (see its own doc
   * comment). This keeps the copy constructor consistent with `clone()` /
   * `clone_into()`, which document and enforce the same no-aliasing
   * guarantee. `bison_handle_to_dynamic()` (`src/rmi/rmi_c.cpp`) is the
   * reason this matters in practice: it copy-constructs a `dynamic` from a
   * caller-owned handle that the caller is free to keep mutating afterward.
   */
  dynamic(const dynamic& that)
      : fields_(that.fields_), methods_(that.methods_), userdata_(that.userdata_), factory_(that.factory_) {
    // methods_ entries are shared_ptr<const method>, so this copy is just a
    // refcount bump per entry -- no clone needed, since a method (including
    // its input_/output_ specs) is never mutated in place after
    // registration. See methods_'s own declaration comment.
    // field_lookup_ is intentionally left empty and rebuilt lazily.
    for (auto& kv : fields_) {
      if (kv.second.is<dynamic_ptr>()) {
        auto& ptr = kv.second.as<dynamic_ptr>();
        if (ptr != nullptr)
          ptr = ptr->clone_ptr();
      }
    }
  }

  dynamic(dynamic&& that) noexcept
      : fields_(std::move(that.fields_)),
        methods_(std::move(that.methods_)),
        userdata_(std::move(that.userdata_)),
        factory_(std::move(that.factory_)) {
    // field_lookup_ is intentionally left empty and rebuilt lazily.
  }

  dynamic& operator=(const dynamic& that) = delete;

  dynamic& operator=(dynamic&& that) {
    if (this != &that) {
      fields_ = std::move(that.fields_);
      methods_ = std::move(that.methods_);
      userdata_ = std::move(that.userdata_);
      factory_ = std::move(that.factory_);
      reset_field_lookup(); // stale pointers; rebuilt lazily
    }
    return *this;
  }
  virtual ~dynamic() {}

  /**
   * @brief Copy this object's fields, methods, userdata and factory into
   *        @p dst, recursively cloning nested `dynamic_ptr` fields via their
   *        own (virtual) `clone_ptr()`.
   *
   * Shared building block for `clone_ptr()` overrides: a subclass override
   * only needs to allocate a fresh instance of its own concrete type and
   * hand it to this method to fill in, rather than re-implementing the
   * field-copying/recursion logic itself.
   *
   * @param dst  Freshly constructed object to copy this object's state into.
   */
  inline void clone_into(dynamic& dst) const {
    dst.fields_ = fields_;
    dst.methods_ = methods_;
    dst.userdata_ = userdata_;
    dst.factory_ = factory_;
    dst.reset_field_lookup();
    for (auto& kv : dst.fields_) {
      if (kv.second.is<dynamic_ptr>()) {
        auto& ptr = kv.second.as<dynamic_ptr>();
        if (ptr != nullptr)
          ptr = ptr->clone_ptr();
      }
    }
  }

  /**
   * @brief Return a deep copy of this object as a `dynamic_ptr`, preserving
   *        the concrete C++ type at every level of the tree.
   *
   * Unlike `clone()` (which returns `dynamic` by value and therefore slices
   * any subclass identity at the top level), `clone_ptr()` is virtual: a
   * subclass with extra behavior (but no extra data members beyond bison
   * fields — the common case for `dynamic` subclasses in this codebase)
   * should override it to allocate a fresh instance of its own type and
   * delegate to `clone_into()`, e.g.:
   * ```cpp
   * dynamic_ptr clone_ptr() const override {
   *   dynamic_ptr result{std::make_shared<my_subclass>(dynamic{})};
   *   clone_into(*result);
   *   return result;
   * }
   * ```
   * The base implementation (used when no override exists) allocates a plain
   * `dynamic`. Because nested `dynamic_ptr` fields are cloned by calling
   * `clone_ptr()` on the child (not `clone()` wrapped in a fresh plain
   * `dynamic`), every level of a cloned tree preserves its original
   * subclass, so `dynamic_cast` to that subclass keeps working on the clone.
   */
  virtual dynamic_ptr clone_ptr() const {
    dynamic_ptr result{std::make_shared<dynamic>()};
    clone_into(*result);
    return result;
  }

  /**
   * @brief Return a deep copy of this object.
   *
   * All fields are copied; nested `dynamic_ptr` fields are recursively cloned
   * (via `clone_ptr()`, so their concrete subclass type is preserved) so the
   * result shares no mutable state with the original.  Methods are shared,
   * not copied (each `methods_` entry is a `shared_ptr<const method>`),
   * which is safe since a `method` is immutable once registered.  The
   * `userdata` pointer is shallow-copied.
   *
   * The top-level return is `dynamic` by value, so callers that need a typed
   * root (e.g. a tree whose root itself is a registered subclass) should call
   * `clone_ptr()` directly and downcast instead.
   */
  inline dynamic clone() const {
    return std::move(*clone_ptr());
  }

  /**
   * @brief Number of numeric-index entries (array-like size).
   *
   * Returns `last_index + 1` where `last_index` is the largest integer key
   * below the named-key threshold (`0x80000000`).
   */
  inline size_t size() const {
    auto it = fields_.lower_bound(key_t{0x80000000u});
    if (it == fields_.begin())
      return 0;
    --it;
    return static_cast<size_t>(it->first.id + 1);
  }

  /**
   * @brief Remove the field at numeric index @p pos.
   * @return `true` if the field existed and was erased.
   */
  inline bool erase(size_t pos) {
    field_lookup_.forget(static_cast<hash_t>(pos));
    return fields_.erase(static_cast<hash_t>(pos)) != 0;
  }

  /** @brief Return `true` if the object has no fields at all. */
  inline bool empty() const {
    return fields_.empty();
  }

  /** @brief Erase all numeric-index (array-like) fields; named fields remain.
   */
  inline void clear() {
    fields_.erase(fields_.begin(), fields_.lower_bound(key_t{0x80000000u}));
    reset_field_lookup(); // numeric pointers now stale; rebuilt lazily
  }

  /**
   * @brief Access or create the field at numeric index @p pos.
   *
   * Inserts an empty (monostate) field if the index does not yet exist.
   *
   * @param pos  Zero-based numeric index.
   * @return Mutable reference to the field at @p pos.
   */
  inline field& operator[](size_t pos) {
    auto key = static_cast<hash_t>(pos);
    auto& v = fields_[key];
    // Correct a confirmed miss cached by `findField()`. An index is otherwise
    // left out of the cache: filling an array would grow it for nothing.
    if (field* known = nullptr; field_lookup_.find(key, known) == detail::field_index::state::missing)
      remember_field(key, v);
    return v;
  }

  /**
   * @brief Read-only access to the field at numeric index @p pos.
   *
   * Inserts an empty (monostate) field if the index does not yet exist
   * (`fields_` is `mutable` so this is permitted on a const object).
   *
   * @param pos  Zero-based numeric index.
   * @return Const reference to the field at @p pos.
   */
  inline const field& operator[](size_t pos) const {
    auto key = static_cast<hash_t>(pos);
    auto& v = fields_[key];
    // Correct a confirmed miss cached by `findField()`. An index is otherwise
    // left out of the cache: filling an array would grow it for nothing.
    if (field* known = nullptr; field_lookup_.find(key, known) == detail::field_index::state::missing)
      remember_field(key, v);
    return v;
  }

  /**
   * @brief Access or create the field named @p name, walking the prototype chain.
   *
   * Resolves the field via `findField` (which caches inherited values into
   * `fields_`).  If the field is not found on this instance or any ancestor,
   * an empty (monostate) entry is created and returned.
   *
   * @param name  Hash key of the field to look up.
   * @return Mutable reference to the resolved or newly created field.
   */
  inline field& operator[](key_t name) {
    auto f = findField(name);
    if (f)
      return *f;
    auto& v = fields_[name];
    remember_field(name, v);
    return v;
  }

  /**
   * @brief Read-only access to the field named @p name, walking the prototype
   *        chain.
   *
   * Behaves identically to the mutable overload but returns a const reference.
   * Creates an empty field in `fields_` if the key is absent throughout the
   * prototype chain (`fields_` is `mutable`).
   *
   * @param name  Hash key of the field to look up.
   * @return Const reference to the resolved or newly created field.
   */
  inline const field& operator[](key_t name) const {
    auto f = findField(name);
    if (f)
      return *f;
    auto& v = fields_[name];
    remember_field(name, v);
    return v;
  }

  /** @brief Mutable named-field access; equivalent to `(*this)[name]`. */
  field& at(key_t name) {
    return (*this)[name];
  }

  /** @brief Const named-field access; equivalent to `(*this)[name]`. */
  const field& at(key_t name) const {
    return (*this)[name];
  }

  /** @brief Mutable numeric-index access; equivalent to `(*this)[pos]`. */
  field& at(size_t pos) {
    return (*this)[pos];
  }

  /** @brief Const numeric-index access; equivalent to `(*this)[pos]`. */
  const field& at(size_t pos) const {
    return (*this)[pos];
  }

  /**
   * @brief Return a mutable reference to field @p name typed as @p T.
   *
   * Creates an empty field entry if @p name is absent, then delegates to
   * `field::as<T>()`.  Throws `std::runtime_error` if the field holds a
   * different type.
   *
   * @tparam T    Requested alternative type.
   * @param  name Key of the field to access.
   * @return Mutable reference to the stored `T` value.
   */
  template <typename T>
  T& as(key_t name) {
    auto& field = fields_[name];
    // Keep the cache correct in case `name` was previously cached as a
    // confirmed miss by `findField()`. Note this intentionally does not
    // search the prototype chain (unlike `operator[](key_t)`) -- it only
    // ever reads/creates the field local to this instance.
    remember_field(name, field);
    return field.as<T>();
  }

  /**
   * @brief Return a const reference to field @p name typed as @p T.
   *
   * Creates an empty field entry if @p name is absent (`fields_` is
   * `mutable`), then delegates to `field::as<T>() const`.  Throws
   * `std::runtime_error` if the field holds a different type.
   *
   * @tparam T    Requested alternative type.
   * @param  name Key of the field to access.
   * @return Const reference to the stored `T` value.
   */
  template <typename T>
  const T& as(key_t name) const {
    auto& field = fields_[name];
    // See the mutable overload's comment: keeps the cache correct in case
    // `name` was previously cached as a confirmed miss by `findField()`.
    remember_field(name, field);
    return field.as<T>();
  }

  /**
   * @brief Return field @p k converted to @p T, or `T{}` if @p k is absent
   *        anywhere in the prototype chain.
   *
   * A default-argument overload (`T dflt = T{}`) used to serve both the
   * "no default" and "explicit default" callers, but (as with
   * `field::as<T>()`, see its own comment) the default argument is
   * constructed at every no-arg call site regardless of whether the field
   * was actually found -- wasteful for a `T` with a non-trivial default
   * constructor (e.g. `dynamic_ptr`). This overload only constructs `T{}`
   * on the miss path; see the explicit-default overload below for callers
   * who want a specific fallback value.
   *
   * @tparam T Requested value type (see `field::get_as<T>()` for the
   *           supported conversions).
   * @param  k Hash key of the field to look up.
   * @return Converted value, or `T{}` if @p k is absent.
   */
  template <typename T>
  T get_as(key_t k) const {
    const auto* f = findField(k);
    if (!f)
      return T{};
    return f->get_as<T>();
  }

  /**
   * @brief Return field @p k converted to @p T, seeding an absent field
   *        with @p dflt instead of `T{}`.
   *
   * @tparam T    Requested value type.
   * @param  k    Hash key of the field to look up.
   * @param  dflt Value returned if @p k is absent anywhere in the chain.
   * @return Converted value, or @p dflt if @p k is absent.
   */
  template <typename T>
  T get_as(key_t k, T dflt) const {
    const auto* f = findField(k);
    if (!f)
      return dflt;
    return f->get_as<T>();
  }

  inline void serialize(stream_serializer& out) const;
  inline void serialize(buffer_serializer& out) const;
  inline void serializeWithSchema(stream_serializer& out) const;
  inline void serializeWithSchema(buffer_serializer& out) const;
  inline static dynamic deserialize(stream_deserializer& in);
  inline static dynamic deserialize(buffer_deserializer& in);
  inline static dynamic deserializeWithSchema(stream_deserializer& in);
  inline static dynamic deserializeWithSchema(buffer_deserializer& in);

  /**
   * @brief Deserialize into a factory-produced instance of the object's
   *        registered concrete class, instead of a plain `dynamic`.
   *
   * Reads the same wire format as `deserialize()`, then inspects the
   * deserialized `CLASS`/`NAMESPACE` fields and calls `create_instance()` to
   * obtain a properly-typed instance (falling back to a plain `dynamic` if
   * the class was never registered, or was registered without a factory).
   * The deserialized field values are then moved onto that instance,
   * replacing whatever defaults the factory/prototype produced. This is
   * what allows `dynamic_cast` to a concrete `cloneable_dynamic` subclass to
   * succeed after loading a serialized tree -- plain `deserialize()` always
   * yields a base `dynamic`, silently discarding the concrete C++ type.
   *
   * @return Factory-produced (or plain `dynamic`-backed) instance with the
   *         deserialized field values applied.
   */
  inline static dynamic_ptr deserialize_instance(stream_deserializer& in);

  /** @brief `buffer_deserializer` counterpart of `deserialize_instance()`. */
  inline static dynamic_ptr deserialize_instance(buffer_deserializer& in);

  /**
   * @brief Turn this object into what `deserialize()` would return for its
   *        serialized bytes, without producing the bytes.
   *
   * Methods, userdata, factory and field attributes are dropped, and nested
   * objects become fresh registered-class instances that share nothing with
   * the caller. A nested object that only this tree refers to is moved from;
   * one that somebody else also holds is copied.
   */
  inline void detach_payload();

  /// @brief Callable type stored in registered class prototypes.
  using factory_fn = std::function<dynamic_ptr()>;

  /**
   * @brief Return a factory that creates a fresh @p T instance with the given
   *        class keys.
   *
   * Convenience helper for the factory-aware `addClass` overload; eliminates
   * the need for typed subclasses to write their own factory lambdas.
   *
   * Example:
   * ```cpp
   * dynamic::addClass("wish"_key, proto,
   *     dynamic::make_factory<import_handler>("wish"_key, "__WishImport"_key));
   * ```
   *
   * @tparam T     Concrete subclass of `dynamic`.
   * @param  ns    Namespace key passed to `instantiate<T>`.
   * @param  klass Class key passed to `instantiate<T>`.
   */
  template <typename T, typename = std::enable_if_t<std::is_base_of_v<dynamic, T>>>
  static factory_fn make_factory(key_t ns, key_t klass) {
    return [ns, klass]() -> dynamic_ptr { return dynamic::instantiate<T>(ns, klass); };
  }

  /**
   * @brief Instantiate a registered class by namespace and class key.
   *
   * Looks up the registered prototype for @p klass in @p ns, copies its
   * factory under the registry read lock, releases the lock, then calls the
   * factory.  If no factory was registered with `addClass`, falls back to
   * constructing a plain `dynamic` — correct for prototype-only classes such as
   * UI elements.
   *
   * @param ns    Namespace key; `0U` for the global namespace.
   * @param klass Class key.
   * @return New instance, or an empty `dynamic_ptr` if the class is not found.
   */
  static dynamic_ptr create_instance(key_t ns, key_t klass) {
    factory_fn factory;
    {
      auto lp = getRegistry().rlock();
      auto ns_it = lp->find(ns);
      if (ns_it == lp->end())
        return {};
      auto cls_it = ns_it->second.find(klass);
      if (cls_it == ns_it->second.end())
        return {};
      factory = cls_it->second->factory_;
    }
    if (factory)
      return factory();
    return dynamic_ptr{new dynamic(dynamic::instantiate(ns, klass))};
  }

  /**
   * @brief Add a field by name if it does not already exist.
   *
   * @param name   Hash key for the new field.
   * @param value  Field value to insert.
   * @return `true` if the field was inserted; `false` if the key was already
   *         present.
   */
  inline bool addField(key_t name, field value) {
    auto result = fields_.emplace(std::make_pair(name, std::move(value)));
    if (result.second)
      // `findField()` may have already cached `name` as a confirmed miss
      // before this field existed.
      remember_field(name, result.first->second);
    return result.second;
  }

  /**
   * @brief Register a callable method on this object.
   *
   * @param name  Hash key for the method.
   * @param m     Method instance (implementation + optional attributes).
   * @return `true` if the method was registered; `false` if the key was
   *         already taken.
   */
  inline bool addMethod(key_t name, method m) {
    return methods_.emplace(name, std::make_shared<const method>(std::move(m))).second;
  }

  /**
   * @brief Iterate over all methods registered directly on this object.
   *
   * @tparam F  Callable with signature `void(key_t, const method&)`.
   * @param  fn  Visitor invoked for each `(key, method)` pair.
   */
  template <typename F>
  void forEachMethod(F&& fn) const {
    for (const auto& kv : methods_) {
      fn(kv.first, *kv.second);
    }
  }

  /** @brief Attach or replace the userdata payload on this object. */
  inline void setUserdata(std::shared_ptr<userdata> userdata) {
    userdata_ = std::move(userdata);
  }

  /** @brief Return the userdata payload, or `nullptr` if none is attached. */
  inline std::shared_ptr<userdata> getUserdata() const {
    return userdata_;
  }

  /**
   * @brief Invoke a method by name.
   *
   * Resolves the method through the instance map then the class chain.
   *
   * @param name    Hash key of the method to call.
   * @param params  Read-only arguments object passed to the method.
   * @return The `dynamic` value returned by the method implementation.
   * @throws std::runtime_error if no method with @p name is found.
   */
  inline dynamic call(key_t name, const dynamic& params) {
    auto* m = findMethod(name);
    if (m == nullptr) {
      auto* fb = findMethod(key_t{CALL_FALLBACK});
      if (fb != nullptr) {
        dynamic wrapper;
        wrapper[key_t{"__name"_key}] = name;
        wrapper[key_t{"__params"_key}] = dynamic_ptr{std::make_shared<dynamic>(params.clone())};
        return fb->call(*this, wrapper);
      }
      throw std::runtime_error("Method not found");
    }
    return m->call(*this, params);
  }

  /**
   * @brief Create a new dynamic object in a specific namespace.
   *
   * @param ns     Hash of the namespace the class was registered in; `0U` for
   *               the global (default) namespace.  When non-zero, the
   *               `__namespace` field is set on the new instance so that
   *               field / method / class lookups target the correct namespace
   *               collection without an additional registry search.
   * @param klass  Hash of the class name.
   * @return A `dynamic` whose `CLASS` field is set to @p klass and, if @p ns
   *         is non-zero, whose `NAMESPACE` field is set to @p ns.
   */
  static dynamic instantiate(const key_t ns, const key_t klass) {
    dynamic obj{klass};
    if (ns.id != 0U) {
      obj.fields_[NAMESPACE] = ns;
    }
    return obj;
  }

  /**
   * @brief Create a new dynamic object in the global namespace.
   * @param klass  Hash of the class name.
   */
  static dynamic instantiate(const key_t klass) {
    return instantiate(key_t{0U}, klass);
  }

  /**
   * @brief Create an instance of a `dynamic` subclass @p T in a namespace.
   *
   * Calls the non-template `instantiate(ns, klass)` to build the base object
   * and moves it into a heap-allocated @p T via `T(dynamic&&)`.
   *
   * @tparam T      Concrete subclass of `dynamic` with a `T(dynamic&&)` ctor.
   * @param  ns     Hash of the namespace; `0U` for the global namespace.
   * @param  klass  Hash of the class name.
   * @return `std::shared_ptr<T>` owning the new instance.
   */
  template <typename T, typename = std::enable_if_t<std::is_base_of_v<dynamic, T>>>
  static std::shared_ptr<T> instantiate(const key_t ns, const key_t klass) {
    return std::make_shared<T>(dynamic::instantiate(ns, klass));
  }

  /**
   * @brief Create an instance of a `dynamic` subclass @p T in the global
   *        namespace.
   * @tparam T     Concrete subclass of `dynamic` with a `T(dynamic&&)` ctor.
   * @param  klass Hash of the class name.
   * @return `std::shared_ptr<T>` owning the new instance.
   */
  template <typename T, typename = std::enable_if_t<std::is_base_of_v<dynamic, T>>>
  static std::shared_ptr<T> instantiate(const key_t klass) {
    return instantiate<T>(key_t{0U}, klass);
  }

  /**
   * @brief Register a class prototype with class-level attribute annotations.
   *
   * Attaches each attribute in @p class_attrs to the `CLASS` field of @p klass
   * before delegating to the base `addClass` overload.  The attributes are
   * surfaced by `handle_describe` as class-level metadata.
   *
   * @param ns          Namespace to register in; `0U` for the global namespace.
   * @param klass       Prototype object; its `CLASS` field must be set.
   * @param parent      Hash of the parent class name (`0U` for a root class).
   * @param class_attrs Attributes to attach to the class (e.g. `DisplayName`).
   * @return `true` on success, `false` on duplicate or cycle.
   */
  static bool addClass(
      const key_t ns,
      dynamic_ptr klass,
      const key_t parent,
      std::vector<std::shared_ptr<const attribute>> class_attrs) {
    for (auto& a : class_attrs)
      (*klass)[CLASS].addAttribute(std::move(a));
    return addClass(ns, std::move(klass), parent);
  }

  /**
   * @brief Register a typed subclass prototype without an explicit cast.
   *
   * Convenience overload for callers that already hold a `std::shared_ptr<T>`
   * (where `T` is a `dynamic` subclass).  The pointer is implicitly narrowed to
   * `dynamic_ptr` before forwarding to the primary overload.
   *
   * @tparam T          Subclass of `dynamic`.
   * @param  ns         Namespace to register in.
   * @param  klass      Prototype as a typed shared pointer.
   * @param  parent     Parent class name hash (`0U` for root).
   * @param  class_attrs Optional class-level attributes.
   */
  template <typename T, typename = std::enable_if_t<std::is_base_of_v<dynamic, T>>>
  static bool addClass(
      const key_t ns,
      std::shared_ptr<T> klass,
      const key_t parent = key_t{0U},
      std::vector<std::shared_ptr<const attribute>> class_attrs = {}) {
    return addClass(ns, dynamic_ptr{std::move(klass)}, parent, std::move(class_attrs));
  }

  /**
   * @brief Register @p klass with an instance factory.
   *
   * @p factory is stored in the prototype so that `create_instance` returns
   * an object of the correct concrete type without virtual dispatch.  All
   * other behaviour (inheritance chain, namespace, duplicate detection) is
   * identical to the zero-factory overload.
   *
   * @p factory comes last (after @p parent) so that calls with explicit parent
   * are unambiguous with the zero-factory overload.  Use `key_t{0U}` for
   * @p parent when there is no parent class.
   *
   * @param ns      Namespace key.
   * @param klass   Prototype for the class being registered.
   * @param parent  Parent class key; `key_t{0U}` for no parent.
   * @param factory Callable that returns a freshly constructed instance.
   * @return `true` on success, `false` on duplicate or cycle.
   */
  static bool addClass(key_t ns, dynamic_ptr klass, key_t parent, factory_fn factory) {
    klass->factory_ = std::move(factory);
    return addClass(ns, std::move(klass), parent);
  }

  /**
   * @brief Register a class prototype in the namespace registry.
   *
   * Sets the `PARENT` field of @p klass to @p parent, sets the `NAMESPACE`
   * field of @p klass to @p ns, and inserts the prototype into the registry
   * under `(ns, class_name)`.  Returns `false` if a class with the same name
   * is already registered in @p ns, or if registering would create a
   * circular inheritance chain within @p ns.
   *
   * @param ns      Hash of the namespace to register in; `0U` for the global
   *                (default) namespace.
   * @param klass   Prototype object; its `CLASS` field must be set.
   * @param parent  Hash of the parent class name (`0U` for a root class).
   * @return `true` on success, `false` on duplicate or cycle.
   */
  static bool addClass(const key_t ns, dynamic_ptr klass, const key_t parent = key_t{0U}) {
    auto name = klass->as<key_t>(CLASS);
    (*klass)[PARENT] = parent;
    (*klass)[NAMESPACE] = ns;

    auto lp = getRegistry().wlock();
    auto& col = (*lp)[ns]; // get or create the namespace's collection

    // Cycle detection: only traverse within the same namespace
    auto ancestor = parent;
    auto it = col.find(parent);
    while (it != col.end() && ancestor != name) {
      ancestor = it->second->parent_key();
      it = col.find(ancestor);
    }

    if (ancestor == name) {
      return false;
    }

    return col.try_emplace(name, std::move(klass)).second;
  }

  /**
   * @brief Find a field on this instance or its class prototype chain.
   *
   * Returns a mutable pointer to the field (caching into `fields_` on first
   * inherited hit), or `nullptr` if not found anywhere in the chain. A
   * confirmed miss is also cached in `field_lookup_`, so
   * repeated lookups of a field that genuinely does not exist (e.g. an
   * optional attribute like "visible" that most instances never set) take
   * the O(1) fast path instead of re-walking the prototype chain -- under
   * the registry lock -- on every call. Any write path that later inserts
   * `name` directly into `fields_` (`addField`, `as<T>`, the numeric-index
   * `operator[]`) overwrites this entry rather than leaving it stale; see
   * their own comments.
   * The correct namespace collection is resolved via `resolveNamespace`.
   *
   * @param name  Hash key to look up.
   * @return Pointer to the resolved field, or `nullptr`.
   */
  field* findField(key_t name) const {
    // O(1): check the pointer cache first (nullptr if confirmed absent).
    {
      field* known = nullptr;
      if (field_lookup_.find(name, known) != detail::field_index::state::unknown)
        return known;
    }

    // O(log N): field present locally but not yet in the cache.
    {
      auto it = fields_.find(name);
      if (it != fields_.end()) {
        field_lookup_.set(name, &it->second);
        return &it->second;
      }
    }

    // Slow path: search the class prototype chain.
    {
      auto lp = getRegistry().rlock();
      // resolveNamespace may write __namespace into fields_, so we must
      // not rely on any iterator captured before this call.
      auto ns = resolveNamespace();
      auto nsIt = lp->find(ns);
      if (nsIt != lp->end()) {
        const auto& col = nsIt->second;
        auto classKey = as<key_t>(CLASS);
        for (auto itClass = col.find(classKey); itClass != col.end();) {
          auto& klass = itClass->second;
          auto itField = klass->fields_.find(name);
          if (itField != klass->fields_.end()) {
            field inherited = itField->second;
            // A dynamic_ptr-valued field's default (e.g. Element's
            // "children", a fresh empty dynamic set once when the class
            // registers) lives on the shared class prototype. Copying the
            // field verbatim would only copy the shared_ptr, so every
            // instance that never sets its own value for `name` would
            // alias the *same* underlying dynamic -- e.g. every
            // "Element"-derived object that never sets "children"
            // explicitly would share one children container, and code
            // that mutates it in place (clear()/indexed assignment, the
            // normal way to populate a dynamic_ptr field) on one instance
            // would silently corrupt every other instance's "children"
            // too. Clone it so each instance that inherits the default
            // gets its own independent copy, same as if the instance had
            // been given a fresh dynamic_ptr of its own.
            if (inherited.is<dynamic_ptr>()) {
              if (const dynamic_ptr& proto_val = inherited.as<dynamic_ptr>())
                inherited = dynamic_ptr{proto_val->clone_ptr()};
            }
            fields_.insert(std::make_pair(name, std::move(inherited)));
            break;
          }
          itClass = col.find(klass->parent_key());
        }
      }
    }

    // Populate cache from whatever the prototype walk may have inserted.
    auto it = fields_.find(name);
    if (it != fields_.end()) {
      field_lookup_.set(name, &it->second);
      return &it->second;
    }
    // Confirmed absent anywhere in the chain: cache the miss itself so the
    // next lookup of `name` is O(1) instead of repeating the registry-locked
    // prototype walk.
    field_lookup_.set(name, nullptr);
    return nullptr;
  }

  /**
   * @brief `findField(name)` through a cache kept by the caller.
   *
   * @param name   Hash key to look up; must be a named (not numeric) key.
   * @param cache  Used for this key of this object only.
   * @return Pointer to the resolved field, or `nullptr`.
   */
  field* findField(key_t name, field_cache& cache) const {
    static_assert(alignof(field) > 1, "field_cache marks a missing field with an address's lowest bit");
    const std::uintptr_t missing = field_cache::missing(missing_revision_);
    if (cache.state_ == missing)
      return nullptr;
    if (cache.state_ != 0 && (cache.state_ & 1u) == 0)
      return reinterpret_cast<field*>(cache.state_);
    field* found = findField(name);
    cache.state_ = found ? reinterpret_cast<std::uintptr_t>(found) : field_cache::missing(missing_revision_);
    return found;
  }

  /**
   * @brief Find a field by name and return a typed pointer if it holds type @p T.
   *
   * Combines `findField` with `field::is<T>()`: returns a non-null pointer only
   * when the field exists and its active alternative is exactly @p T.  Returns
   * `nullptr` when the field is absent or holds a different type.
   *
   * @tparam T    Requested alternative type (e.g. `std::string`, `dynamic_ptr`).
   * @param  name Hash key to look up.
   * @return Pointer to the stored @p T value, or `nullptr`.
   */
  template <typename T>
  T* findField(key_t name) const {
    field* f = findField(name);
    return (f && f->is<T>()) ? &f->as<T>() : nullptr;
  }

  /**
   * @brief Find a method on this instance or its class prototype chain.
   *
   * Returns a pointer to the method (caching a shared reference into
   * `methods_` on first inherited hit), or `nullptr` if not found anywhere
   * in the chain. Unlike `findField()`'s inherited-default caching, the
   * cached entry is *shared* (via `shared_ptr<const method>`) with the class
   * prototype rather than cloned: a `method` (including its `input_`/
   * `output_` specs) is never mutated in place after registration -- see
   * `methods_`'s declaration comment -- so aliasing it across every instance
   * that inherits it is safe and avoids a per-instance deep copy.
   * The correct namespace collection is resolved via `resolveNamespace`.
   *
   * @param name  Hash key to look up.
   * @return Pointer to the resolved method, or `nullptr`.
   */
  const method* findMethod(key_t name) const {
    // Fast path: method already cached in this instance.
    {
      auto it = methods_.find(name);
      if (it != methods_.end())
        return it->second.get();
    }

    // Slow path: search the class prototype chain.
    {
      auto lp = getRegistry().rlock();
      auto ns = resolveNamespace();
      auto nsIt = lp->find(ns);
      if (nsIt != lp->end()) {
        const auto& col = nsIt->second;
        for (auto itClass = col.find(as<key_t>(CLASS)); itClass != col.end();) {
          auto& klass = itClass->second;
          auto itMethod = klass->methods_.find(name);
          if (itMethod != klass->methods_.end()) {
            // Share the class prototype's method object directly (refcount
            // bump only) instead of cloning it.
            methods_.insert(std::make_pair(name, itMethod->second));
            break;
          }
          itClass = col.find(klass->parent_key());
        }
      }
    }

    auto it = methods_.find(name);
    return it != methods_.end() ? it->second.get() : nullptr;
  }

  /**
   * @brief Walk the class chain looking for a registered prototype named
   *        @p name.
   *
   * Uses the instance's namespace (resolved via `resolveNamespace`) to
   * select the correct collection before walking the chain.
   *
   * @param name  Hash of the class to search for.
   * @return Non-owning pointer to the prototype `dynamic`, or `nullptr` if
   *         @p name is not found in this object's ancestry.
   */
  dynamic* findClass(key_t name) const {
    auto lp = getRegistry().rlock();
    auto ns = resolveNamespace();
    auto nsIt = lp->find(ns);
    if (nsIt == lp->end())
      return nullptr;
    const auto& col = nsIt->second;
    auto klass = as<key_t>(CLASS);
    auto it = col.find(klass);
    while (it != col.end() && klass != name) {
      klass = it->second->parent_key();
      it = col.find(klass);
    }

    return it != col.end() ? it->second.get() : nullptr;
  }

  /**
   * @brief Iterate over every field in insertion order.
   *
   * @tparam F  Callable with signature `void(key_t, const field&)`.
   * @param  fn  Visitor invoked for each `(key, field)` pair.
   */
  template <typename F>
  void forEach(F&& fn) const {
    for (const auto& kv : fields_) {
      fn(kv.first, kv.second);
    }
  }

  /**
   * @brief Iterate over every `dynamic_ptr` child field cast to type @p T.
   *
   * Filters `fields_` to entries whose value is a `dynamic_ptr`, then attempts
   * a `dynamic_cast` to `T*`.  Only children that succeed the cast invoke @p fn.
   * Fields that are not `dynamic_ptr`, or whose pointed-to object is not a @p T,
   * are silently skipped.
   *
   * @tparam T  Concrete subclass of `dynamic`.
   * @tparam F  Callable with signature `void(key_t, T&)`.
   * @param  fn Visitor invoked for each matching child.
   */
  template <typename T, typename F, typename = std::enable_if_t<std::is_base_of_v<dynamic, T>>>
  void forEachChild(F&& fn) const {
    for (const auto& kv : fields_) {
      if (kv.second.is<dynamic_ptr>()) {
        const auto& ptr = kv.second.as<dynamic_ptr>();
        if (auto* typed = dynamic_cast<T*>(ptr.get())) {
          fn(kv.first, *typed);
        }
      }
    }
  }

  /**
   * @brief Return the process-wide namespace registry (thread-safe via
   *        `synchronized`).
   *
   * The registry is a `namespace_map`: an outer map keyed by namespace hash
   * (`0U` = global) whose values are `collection` maps (class name →
   * prototype `dynamic_ptr`).
   */
  static inline synchronized<namespace_map>& getRegistry() {
    static synchronized<namespace_map> registry;
    return registry;
  }

 private:
  mutable std::map<key_t, field> fields_;
  /// @brief Methods registered directly on this instance, plus any inherited
  ///        entries cached by `findMethod()`. Stored as `shared_ptr<const
  ///        method>` rather than by value: a `method` is immutable once
  ///        constructed (nothing in this codebase mutates `fn_`/`input_`/
  ///        `output_`/`attrs_` after `addMethod()`/`findMethod()`'s caching
  ///        inserts it), so sharing one instance across every `dynamic` that
  ///        registers or inherits it is safe and avoids an O(sessions ×
  ///        methods) blow-up of duplicated method+spec storage when many
  ///        instances of the same class are alive at once (e.g. one RMI
  ///        server hosting many client sessions' objects).
  mutable std::unordered_map<key_t, std::shared_ptr<const method>, key_t, key_t> methods_;
  /// @brief O(1) pointer cache into `fields_`, filled lazily. Emptied on copy
  ///        and move so stale pointers from the source object are never reused.
  mutable detail::field_index field_lookup_;
  /// @brief Changes whenever a field confirmed missing may have come into
  ///        existence, so a `field_cache` holding that miss looks again.
  mutable std::uint32_t missing_revision_ = 0;
  mutable std::shared_ptr<userdata> userdata_;
  factory_fn factory_; // set once by the factory-aware addClass; empty → plain-dynamic fallback

  /// @brief Give a deserialized object the concrete type of its class.
  inline static dynamic_ptr to_instance(dynamic&& dyn);
  inline static dynamic_ptr detach_nested(dynamic_ptr ptr);

  /// @brief Parent class of a registered prototype. Does not touch the lookup
  /// index: threads that share a prototype hold only the registry's read lock.
  key_t parent_key() const {
    auto it = fields_.find(PARENT);
    return it != fields_.end() ? it->second.get_as<key_t>() : key_t{0U};
  }

  /// @brief Record that @p name is stored at @p f, replacing a confirmed miss.
  void remember_field(key_t name, field& f) const {
    if (field_lookup_.set(name, &f) == detail::field_index::state::missing)
      ++missing_revision_;
  }

  /// @brief Forget every resolved address and confirmed miss.
  void reset_field_lookup() const {
    field_lookup_.clear();
    ++missing_revision_;
  }

  /**
   * @brief Resolve and cache the namespace for this instance's class chain.
   *
   * 1. If `__namespace` is already in `fields_`, it is returned immediately.
   * 2. If absent, the global namespace (`0U`) is cached and returned.
   *
   * This result is cached in `fields_[NAMESPACE]` so that subsequent calls
   * are O(1).  The write to `fields_` is safe because `fields_` is `mutable`
   * and single-instance mutations are documented as non-thread-safe.
   *
   * @return The namespace hash to use for prototype chain traversal.
   */
  key_t resolveNamespace() const {
    // 1. Return cached value if present.
    auto nsField = fields_.find(NAMESPACE);
    if (nsField != fields_.end() && nsField->second.is<key_t>()) {
      return nsField->second.as<key_t>();
    }

    // 2. Absent namespace means global namespace.
    fields_[NAMESPACE] = key_t{0U};
    return key_t{0U};
  }
};

/**
 * @brief CRTP mixin that gives a `dynamic` subclass a correct,
 *        type-preserving `clone_ptr()` without writing it by hand.
 *
 * Writing `clone_ptr()` manually on every subclass (see `dynamic::clone_ptr`)
 * is easy to forget — and every subclass override looks identical, since it
 * always just allocates a fresh instance of its own type and delegates to
 * `clone_into()`. Inheriting from `cloneable_dynamic<Derived>` instead of
 * `dynamic` directly generates that override once, correctly, for you:
 * ```cpp
 * class my_subclass : public bison::cloneable_dynamic<my_subclass> {
 *  public:
 *   explicit my_subclass(dynamic&& base) : cloneable_dynamic(std::move(base)) {}
 * };
 * ```
 *
 * Requires `Derived` to have a `Derived(dynamic&&)` constructor — the same
 * convention every `dynamic` subclass in this codebase already follows for
 * `dynamic::instantiate<T>()`.
 *
 * Only the immediate `Derived` gets a correct `clone_ptr()` this way: a
 * further subclass of `Derived` (multi-level hierarchies) still needs its
 * own `cloneable_dynamic<MoreDerived>` (or a manual override) to stay
 * clone-correct at its own level, exactly as it would need its own
 * `dynamic::instantiate<MoreDerived>()` call site today.
 */
template <typename Derived>
class cloneable_dynamic : public dynamic {
 public:
  explicit cloneable_dynamic(dynamic&& base) : dynamic(std::move(base)) {}

  dynamic_ptr clone_ptr() const override {
    dynamic_ptr result{std::make_shared<Derived>(dynamic{})};
    clone_into(*result);
    return result;
  }
};

inline dynamic method::call(dynamic& self, const dynamic& params) const {
  return fn_(self, params);
}

inline dynamic_ptr::dynamic_ptr(const std::shared_ptr<dynamic>& that) : std::shared_ptr<dynamic>(that) {}

inline dynamic_ptr::dynamic_ptr(std::shared_ptr<dynamic>&& that) : std::shared_ptr<dynamic>(std::move(that)) {}

inline dynamic_ptr& dynamic_ptr::operator=(const std::shared_ptr<dynamic>& that) {
  std::shared_ptr<dynamic>::operator=(that);
  return *this;
}

inline dynamic_ptr& dynamic_ptr::operator=(std::shared_ptr<dynamic>&& that) {
  std::shared_ptr<dynamic>::operator=(std::move(that));
  return *this;
}

inline dynamic_ptr::dynamic_ptr(dynamic&& that) : std::shared_ptr<dynamic>(new dynamic{std::move(that)}) {}

inline dynamic_ptr::dynamic_ptr(key_t klass) : std::shared_ptr<dynamic>(new dynamic{klass}) {}

inline dynamic_ptr::dynamic_ptr(key_t klass, std::map<key_t, field>&& fields)
    : std::shared_ptr<dynamic>(new dynamic{klass, std::move(fields)}) {}

inline void field::serialize(stream_serializer& out) const {
  buffer_serializer buffered;
  serialize(buffered);
  const auto& bytes = buffered.buffer();
  out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

inline field field::deserialize(stream_deserializer& in) {
  const auto type = in.read<unsigned char>();
  switch (type) {
    case field::tag_of<std::monostate>():
      return field{std::monostate{}};
    case field::tag_of<hash_t>():
      return field{in.read<hash_t>()};
    case field::tag_of<key_t>():
      return field{in.read<key_t>()};
    case field::tag_of<bool>():
      return field{in.read<bool>()};
    case field::tag_of<int32_t>():
      return field{in.read<int32_t>()};
    case field::tag_of<float>():
      return field{in.read<float>()};
    case field::tag_of<dynamic_ptr>(): {
      if (!in.read<bool>())
        return field{std::shared_ptr<dynamic>{}};
      return field{dynamic::deserialize_instance(in)};
    }
    case field::tag_of<std::string>(): {
      std::string s;
      in.read(s);
      return field{std::move(s)};
    }
    case field::tag_of<std::vector<bool>>(): {
      std::vector<bool> v;
      in.read(v);
      return field{std::move(v)};
    }
    case field::tag_of<std::vector<int32_t>>(): {
      std::vector<int32_t> v;
      in.read(v);
      return field{std::move(v)};
    }
    case field::tag_of<std::vector<float>>(): {
      std::vector<float> v;
      in.read(v);
      return field{std::move(v)};
    }
    case field::tag_of<std::vector<uint8_t>>(): {
      std::vector<uint8_t> v;
      in.read(v);
      return field{std::move(v)};
    }
    default:
      throw std::runtime_error("Not implemented");
  }
}

inline void dynamic::serialize(stream_serializer& out) const {
  buffer_serializer buffered;
  serialize(buffered);
  const auto& bytes = buffered.buffer();
  out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

inline void dynamic::serializeWithSchema(stream_serializer& out) const {
  buffer_serializer buffered;
  serializeWithSchema(buffered);
  const auto& bytes = buffered.buffer();
  out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

inline dynamic dynamic::deserialize(stream_deserializer& in) {
  dynamic dyn{};
  const size_t count = static_cast<size_t>(in.read_varint());
  for (size_t i = 0; i < count; ++i) {
    auto key = in.read<key_t>();
    dyn.fields_[key] = field::deserialize(in);
  }

  return dyn;
}

inline dynamic_ptr dynamic::deserialize_instance(stream_deserializer& in) {
  dynamic dyn = dynamic::deserialize(in);
  auto ns = dyn.get_as<key_t>(NAMESPACE);
  auto klass = dyn.get_as<key_t>(CLASS);
  dynamic_ptr instance = create_instance(ns, klass);
  if (!instance)
    return dynamic_ptr{std::move(dyn)};
  for (auto& kv : dyn.fields_) {
    instance->fields_[kv.first] = std::move(kv.second);
  }
  instance->reset_field_lookup(); // stale pointers; rebuilt lazily
  return instance;
}

inline dynamic dynamic::deserializeWithSchema(stream_deserializer& in) {
  dynamic dyn{};
  auto ns = in.read<key_t>();
  auto klass = in.read<key_t>();
  auto lp = getRegistry().rlock();
  auto nsIt = lp->find(ns);
  if (nsIt == lp->end())
    return dyn;
  const auto& col = nsIt->second;
  auto it = col.find(klass);

  while (it != col.end()) {
    for (const auto& kv : it->second->fields_) {
      dyn.fields_[kv.first] = field::deserialize(in);
    }
    klass = it->second->parent_key();
    it = col.find(klass);
  }

  return dyn;
}

inline void field::serialize(buffer_serializer& out) const {
  const field_base& fb = static_cast<const field_base&>(*this);
  out.write(static_cast<unsigned char>(fb.index()));
  std::visit(
      [&out](const auto& v) {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, std::monostate>) {
        } else if constexpr (std::is_same_v<T, dynamic_ptr>) {
          out.write(v != nullptr);
          if (v != nullptr) {
            v->serialize(out);
          }
        } else {
          out.write(v);
        }
      },
      fb);
}

inline field field::deserialize(buffer_deserializer& in) {
  const auto type = in.read<unsigned char>();
  switch (type) {
    case field::tag_of<std::monostate>():
      return field{std::monostate{}};
    case field::tag_of<hash_t>():
      return field{in.read<hash_t>()};
    case field::tag_of<key_t>():
      return field{in.read<key_t>()};
    case field::tag_of<bool>():
      return field{in.read<bool>()};
    case field::tag_of<int32_t>():
      return field{in.read<int32_t>()};
    case field::tag_of<float>():
      return field{in.read<float>()};
    case field::tag_of<dynamic_ptr>(): {
      if (!in.read<bool>())
        return field{std::shared_ptr<dynamic>{}};
      return field{dynamic::deserialize_instance(in)};
    }
    case field::tag_of<std::string>(): {
      std::string s;
      in.read(s);
      return field{std::move(s)};
    }
    case field::tag_of<std::vector<bool>>(): {
      std::vector<bool> v;
      in.read(v);
      return field{std::move(v)};
    }
    case field::tag_of<std::vector<int32_t>>(): {
      std::vector<int32_t> v;
      in.read(v);
      return field{std::move(v)};
    }
    case field::tag_of<std::vector<float>>(): {
      std::vector<float> v;
      in.read(v);
      return field{std::move(v)};
    }
    case field::tag_of<std::vector<uint8_t>>(): {
      std::vector<uint8_t> v;
      in.read(v);
      return field{std::move(v)};
    }
    default:
      throw std::runtime_error("Not implemented");
  }
}

inline void dynamic::serialize(buffer_serializer& out) const {
  out.write_varint(fields_.size());
  for (const auto& kv : fields_) {
    out.write(kv.first);
    kv.second.serialize(out);
  }
}

inline void dynamic::serializeWithSchema(buffer_serializer& out) const {
  auto lp = getRegistry().rlock();
  auto klass = as<key_t>(CLASS);
  auto ns = resolveNamespace();
  auto nsIt = lp->find(ns);

  out.write(ns);
  out.write(klass);
  if (nsIt == lp->end())
    return;
  const auto& col = nsIt->second;
  auto it = col.find(klass);
  while (it != col.end()) {
    for (const auto& kv : it->second->fields_) {
      auto instance_it = fields_.find(kv.first);
      if (instance_it != fields_.end()) {
        instance_it->second.serialize(out);
      } else {
        kv.second.serialize(out);
      }
    }
    klass = it->second->parent_key();
    it = col.find(klass);
  }
}

inline dynamic dynamic::deserialize(buffer_deserializer& in) {
  dynamic dyn{};
  const size_t count = static_cast<size_t>(in.read_varint());
  for (size_t i = 0; i < count; ++i) {
    auto key = in.read<key_t>();
    dyn.fields_[key] = field::deserialize(in);
  }
  return dyn;
}

inline dynamic_ptr dynamic::deserialize_instance(buffer_deserializer& in) {
  return to_instance(dynamic::deserialize(in));
}

inline void dynamic::detach_payload() {
  methods_.clear();
  userdata_.reset();
  factory_ = nullptr;
  reset_field_lookup();
  for (auto& kv : fields_) {
    kv.second.attributes_.clear();
    if (kv.second.is<dynamic_ptr>()) {
      auto& ptr = kv.second.as<dynamic_ptr>();
      ptr = detach_nested(std::move(ptr));
    }
  }
}

inline dynamic_ptr dynamic::detach_nested(dynamic_ptr ptr) {
  if (!ptr)
    return ptr;
  // A plain object that only this tree refers to already is what
  // deserialize() would build: keep the node. Reading the namespace first
  // materializes its inherited default, as to_instance() does.
  if (ptr.use_count() == 1 && typeid(*ptr) == typeid(dynamic) && !ptr->get_as<key_t>(NAMESPACE) &&
      !ptr->get_as<key_t>(CLASS)) {
    ptr->detach_payload();
    return ptr;
  }
  dynamic plain;
  // The copy leaves grandchildren with a second owner, so they are copied in
  // turn; a moved map keeps them exclusively owned.
  if (ptr.use_count() == 1)
    plain.fields_ = std::move(ptr->fields_);
  else
    plain.fields_ = ptr->fields_;
  plain.detach_payload();
  return to_instance(std::move(plain));
}

inline dynamic_ptr dynamic::to_instance(dynamic&& dyn) {
  auto ns = dyn.get_as<key_t>(NAMESPACE);
  auto klass = dyn.get_as<key_t>(CLASS);
  dynamic_ptr instance = create_instance(ns, klass);
  if (!instance)
    return dynamic_ptr{std::move(dyn)};
  for (auto& kv : dyn.fields_) {
    instance->fields_[kv.first] = std::move(kv.second);
  }
  instance->reset_field_lookup(); // stale pointers; rebuilt lazily
  return instance;
}

inline dynamic dynamic::deserializeWithSchema(buffer_deserializer& in) {
  dynamic dyn{};
  auto ns = in.read<key_t>();
  auto klass = in.read<key_t>();
  auto lp = getRegistry().rlock();
  auto nsIt = lp->find(ns);
  if (nsIt == lp->end())
    return dyn;
  const auto& col = nsIt->second;
  auto it = col.find(klass);

  while (it != col.end()) {
    for (const auto& kv : it->second->fields_) {
      dyn.fields_[kv.first] = field::deserialize(in);
    }
    klass = it->second->parent_key();
    it = col.find(klass);
  }

  return dyn;
}

namespace extensions {

/**
 * @brief Parse a JSON string and return the root object as a `dynamic_ptr`.
 *
 * JSON types are mapped as follows: `null` → null `shared_ptr<dynamic>`,
 * `bool` → `bool`, integers → `int32_t`, floats → `float`,
 * strings → `std::string`, arrays → index-keyed `dynamic`,
 * objects → hash-keyed `dynamic`.
 *
 * @param json  UTF-8 JSON text.
 * @return Root `dynamic_ptr` parsed from @p json.
 * @throws std::exception on parse error.
 */
dynamic_ptr from_json(std::string json);

/**
 * @brief Parse a YAML string and return the root object as a `dynamic_ptr`.
 *
 * Plain scalar coercion follows YAML 1.1 conventions (null aliases, boolean
 * aliases, integer, float, string).  Mappings become hash-keyed `dynamic`
 * objects; sequences become index-keyed `dynamic` objects.
 *
 * @param yaml  UTF-8 YAML text.
 * @return Root `dynamic_ptr` parsed from @p yaml.
 * @throws std::exception on parse error.
 */
dynamic_ptr from_yaml(std::string yaml);

/**
 * @brief Serialize @p d to a JSON string.
 *
 * Field-value types are mapped as follows: null/monostate → JSON `null`,
 * `bool` → JSON boolean, `int32_t` → JSON integer, `float` → JSON float,
 * `std::string` → JSON string, `dynamic_ptr` → nested JSON object,
 * numeric vectors → JSON arrays, `std::vector<uint8_t>` → lowercase hex
 * string, `hash_t`/`key_t` → resolved name or `"#<decimal>"`.
 *
 * Field keys are resolved via @p keys (a hash-ID → name map).  Because
 * `key_t` is a one-way FNV-1a hash, keys absent from the map are emitted
 * as `"#<decimal>"`.
 *
 * @param d       Source object.
 * @param keys    Hash-ID to display-name map used to resolve field keys.
 * @param indent  Indentation width in spaces; pass -1 for compact output.
 * @return UTF-8 JSON string representation of @p d.
 */
std::string to_json(const dynamic& d, const std::unordered_map<uint32_t, std::string>& keys = {}, int indent = 2);

/**
 * @brief Serialize @p d to a YAML string.
 *
 * Produces block-style YAML.  Field-value types are mapped as follows:
 * null/monostate → `null`, `bool` → `true`/`false`, `int32_t` → integer,
 * `float` → decimal (with trailing `.0` when needed to distinguish from
 * integers), `std::string` → double-quoted string, `dynamic_ptr` → nested
 * YAML mapping, numeric vectors → YAML sequences, `std::vector<uint8_t>` →
 * double-quoted lowercase hex string, `hash_t`/`key_t` → resolved name or
 * `"#<decimal>"`.
 *
 * Field key resolution follows the same rules as `to_json`.
 *
 * @param d     Source object.
 * @param keys  Hash-ID to display-name map used to resolve field keys.
 * @return UTF-8 YAML string representation of @p d.
 * @throws std::runtime_error on internal libyaml emitter failure.
 */
std::string to_yaml(const dynamic& d, const std::unordered_map<uint32_t, std::string>& keys = {});

} // namespace extensions

} // namespace bdg::bison
