// SPDX-License-Identifier: GPL-3.0-or-later
// Host check of the source-editing rules (remote/source_edit.h): the fields of a source type, the
// checks before Save, and how a saved secret stays hidden. No network, no server, no JSON parser.
// tools/check-source-edit.py runs it.
#include "remote/source_edit.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace Eden::Remote;

namespace {
int failures = 0;
void Expect(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

const FieldSpec* FindField(const std::vector<FieldSpec>& fields, const std::string& key) {
    for (const FieldSpec& field : fields)
        if (field.key == key) return &field;
    return nullptr;
}
} // namespace

int main() {
    // Criteria 4 and 5: RomM has its settings fields, passwords and tokens are secrets, and the
    // address is required.
    const std::vector<FieldSpec>& romm = RommFields();
    Expect(romm.size() >= 4, "RomM has its fields");
    const FieldSpec* url = FindField(romm, "url");
    const FieldSpec* token = FindField(romm, "token");
    const FieldSpec* password = FindField(romm, "password");
    Expect(url != nullptr && url->required && url->kind == FieldKind::url, "RomM address is a required url");
    Expect(token != nullptr && token->kind == FieldKind::secret, "RomM token is a secret");
    Expect(password != nullptr && password->kind == FieldKind::secret, "RomM password is a secret");
    for (const FieldSpec& field : romm) Expect(!field.label.empty(), "every RomM field has a label");

    // Criterion 6: Save is refused while a required field is empty.
    SourceDraft draft;
    draft.type = "romm";
    draft.name = "Living room";
    draft.values = {{"url", ""}, {"token", "rmm_secret_token"}};
    DraftCheck check = CheckDraft(draft, romm, {"Home"});
    Expect(check.problem == DraftProblem::empty_required, "an empty required field is refused");
    Expect(check.key == "url", "the refusal names the field's key");
    draft.values[0].value = "   ";
    Expect(CheckDraft(draft, romm, {"Home"}).problem == DraftProblem::empty_required,
           "a blank required field is refused");

    // Criterion 7: Save is refused with a message when another source has the same name.
    draft.values[0].value = "http://192.168.1.20:3000";
    draft.name = "Home";
    check = CheckDraft(draft, romm, {"Home", "Office"});
    Expect(check.problem == DraftProblem::duplicate_name, "a duplicate name is refused");
    Expect(check.key == "name", "the refusal names the name");
    Expect(CheckDraft(draft, romm, {"Office"}).problem == DraftProblem::none,
           "a different name is accepted");
    // Editing the source keeps its own name: it is not "another" source.
    draft.name = "Office";
    Expect(CheckDraft(draft, romm, {"Home"}).problem == DraftProblem::none,
           "a name kept from the edited source is accepted");

    // No name at all is refused.
    draft.name = "  ";
    Expect(CheckDraft(draft, romm, {"Home"}).problem == DraftProblem::empty_name, "an empty name is refused");

    // Criterion 5 and 10: a secret shows dots, never its value.
    const std::string shown = ShownValue(*token, "rmm_secret_token");
    Expect(shown != "rmm_secret_token", "a secret's value never shows");
    Expect(shown == SecretMask(), "a secret shows the dots");
    Expect(!shown.empty(), "the dots are not empty");
    Expect(ShownValue(*url, "http://192.168.1.20:3000") == "http://192.168.1.20:3000",
           "a field that is not a secret shows its value");

    // Editing keeps a saved secret when nothing new was typed; a new one replaces it.
    const std::vector<SourceValue> saved = {{"url", "http://old:3000"}, {"token", "old-token"}};
    const std::vector<SourceValue> typed = {{"url", "http://new:3000"}, {"token", ""}};
    const std::vector<SourceValue> merged = MergeValues(romm, typed, saved);
    const auto merged_value = [&](const char* key) {
        for (const SourceValue& value : merged)
            if (value.key == key) return value.value;
        return std::string{};
    };
    Expect(merged_value("url") == "http://new:3000", "a changed field takes the typed value");
    Expect(merged_value("token") == "old-token", "an unchanged secret keeps its saved value");
    const std::vector<SourceValue> replaced = MergeValues(romm, {{"token", "new-token"}}, saved);
    bool replaced_ok = false;
    for (const SourceValue& value : replaced)
        if (value.key == "token") replaced_ok = value.value == "new-token";
    Expect(replaced_ok, "a typed secret replaces the saved one");
    // Unknown keys are not kept: only the type's fields go in sources.json.
    bool unknown = false;
    for (const SourceValue& value : MergeValues(romm, {{"bogus", "x"}}, saved))
        unknown = unknown || value.key == "bogus";
    Expect(!unknown, "a key the type does not define is ignored");

    if (failures == 0) std::printf("source edit check: PASS\n");
    return failures == 0 ? 0 : 1;
}
