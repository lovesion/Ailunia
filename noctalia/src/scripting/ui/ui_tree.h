#pragma once

#include <memory>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

namespace ui {

  // One ui.segmented option: the label shown in the segment, the optional glyph
  // drawn beside it, the optional tooltip (required for a glyph-only option),
  // and the value the onChange callback reports (a bare string option defaults
  // to label = value, no glyph).
  struct UiOption {
    std::string label;
    std::string glyph;
    std::string value;
    std::string tooltip;

    bool operator==(const UiOption&) const = default;
  };

  // A single prop value in a declarative UI tree. Numbers are always double
  // (Luau numbers); number arrays carry data series (e.g. graph values), string
  // arrays carry option lists (e.g. select options), and option arrays carry
  // ui.segmented options.
  using UiTreeValue =
      std::variant<bool, double, std::string, std::vector<double>, std::vector<std::string>, std::vector<UiOption>>;

  // A plugin builds a tree of values on its worker. Only the data is shared,
  // never the host's controls, input state or script VM.
  struct UiTreeNode {
    std::string type; // "column", "row", "label", "glyph", ...
    std::string key;  // stable identity for keyed reconciliation ("" = positional)
    std::unordered_map<std::string, UiTreeValue> props;
    std::vector<UiTreeNode> children;

    bool operator==(const UiTreeNode&) const = default;
  };

  // One immutable root per render, shared by the replay state and all hosts.
  using UiTree = std::shared_ptr<const UiTreeNode>;

  // Even a content-identical replacement should share the latest snapshot.
  // A missing patch keeps the old tree, including across panel close/reopen.
  inline bool adoptTree(UiTree& current, const UiTree& next) {
    if (!next || current == next) return false;
    const bool changed = !current || *current != *next;
    current = next;
    return changed;
  }

} // namespace ui
