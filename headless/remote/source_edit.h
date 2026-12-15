// SPDX-License-Identifier: GPL-3.0-or-later
// Rules for adding and editing a download source (Settings > Downloads): the fields a source type
// shows, the checks before Save, and how a saved secret stays hidden. Pure C++ so host checks
// reach them without a server or a JSON library (remote/source_edit.cpp).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace Eden::Remote {

enum class FieldKind : std::uint8_t { text, url, secret, number, boolean };

struct FieldSpec {
    std::string key;
    std::string label;
    FieldKind kind = FieldKind::text;
    bool required = false;
};

// The fields of a RomM source, in the order the add and edit screens show them.
const std::vector<FieldSpec>& RommFields();
// The name RomM shows in the list of source types.
const char* RommTypeName();

struct SourceValue {
    std::string key;
    std::string value;
};

// What the add and edit screens have for a source before Save.
struct SourceDraft {
    std::string name;
    std::string type;
    std::vector<SourceValue> values;
};

enum class DraftProblem : std::uint8_t { none, empty_name, empty_required, duplicate_name };

struct DraftCheck {
    DraftProblem problem = DraftProblem::none;
    std::string key;
    std::string label;
};

// Checks a draft before it is saved. other_names: the names of the other sources in sources.json.
DraftCheck CheckDraft(const SourceDraft& draft, const std::vector<FieldSpec>& fields,
                      const std::vector<std::string>& other_names);
// What the edit screen shows for a field's saved value: a secret value is never shown.
std::string ShownValue(const FieldSpec& field, const std::string& saved);
// The dots a secret field shows instead of its value.
const char* SecretMask();
// The values to save: only fields the type defines, and on edit a secret field left empty keeps
// its saved value.
std::vector<SourceValue> MergeValues(const std::vector<FieldSpec>& fields,
                                     const std::vector<SourceValue>& typed,
                                     const std::vector<SourceValue>& saved);

} // namespace Eden::Remote
