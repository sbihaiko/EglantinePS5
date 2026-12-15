// SPDX-License-Identifier: GPL-3.0-or-later
// Rules for adding and editing a download source; see source_edit.h.
#include "remote/source_edit.h"

#include <algorithm>
#include <cctype>

namespace Eden::Remote {
namespace {

std::string Trimmed(const std::string& text) {
    std::size_t first = 0;
    while (first < text.size() && std::isspace(static_cast<unsigned char>(text[first]))) ++first;
    std::size_t last = text.size();
    while (last > first && std::isspace(static_cast<unsigned char>(text[last - 1]))) --last;
    return text.substr(first, last - first);
}

std::string ValueOf(const std::vector<SourceValue>& values, const std::string& key) {
    for (const SourceValue& value : values)
        if (value.key == key) return value.value;
    return {};
}

} // namespace

const std::vector<FieldSpec>& RommFields() {
    static const std::vector<FieldSpec> fields = {
        {"url", "Address", FieldKind::url, true},
        {"token", "Token", FieldKind::secret, false},
        {"username", "User name", FieldKind::text, false},
        {"password", "Password", FieldKind::secret, false},
        {"platform", "Platform", FieldKind::text, false},
    };
    return fields;
}

const char* RommTypeName() { return "RomM"; }

DraftCheck CheckDraft(const SourceDraft& draft, const std::vector<FieldSpec>& fields,
                      const std::vector<std::string>& other_names) {
    const std::string name = Trimmed(draft.name);
    if (name.empty()) return {DraftProblem::empty_name, "name", "Name"};
    for (const std::string& other : other_names)
        if (!Trimmed(other).empty() && Trimmed(other) == name) return {DraftProblem::duplicate_name, "name", "Name"};
    for (const FieldSpec& field : fields)
        if (field.required && Trimmed(ValueOf(draft.values, field.key)).empty())
            return {DraftProblem::empty_required, field.key, field.label};
    return {};
}

std::string ShownValue(const FieldSpec& field, const std::string& saved) {
    if (field.kind == FieldKind::secret) return saved.empty() ? std::string{} : std::string{SecretMask()};
    return saved;
}

const char* SecretMask() { return "\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2"; }

std::vector<SourceValue> MergeValues(const std::vector<FieldSpec>& fields,
                                     const std::vector<SourceValue>& typed,
                                     const std::vector<SourceValue>& saved) {
    std::vector<SourceValue> merged;
    merged.reserve(fields.size());
    for (const FieldSpec& field : fields) {
        std::string value = ValueOf(typed, field.key);
        if (field.kind == FieldKind::secret && value.empty()) value = ValueOf(saved, field.key);
        merged.push_back({field.key, std::move(value)});
    }
    return merged;
}

} // namespace Eden::Remote
