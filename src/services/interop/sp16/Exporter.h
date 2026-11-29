// The stock project exporter (plan §11.4): the importer's tables in reverse. The model goes back into StockIR
// through the reverse semantic rules (model → IR), then into a stock tree through the property tables (IR → tree):
//
//   - over the original (source/original.prj) when the project was imported: the original is imported again (the
//     reference) and everywhere the project still equals the reference, the original's own value is kept — what was
//     not edited leaves the file as it came (clamped values, guesses, unknown properties and nodes, locks in slots
//     freesp16 does not know, the step blobs byte for byte). Edited properties are written in the var type and
//     spelling the original uses for them; edited patterns are merged record by record into the original's steps.
//   - else into a fresh tree in the observed 1.6x schema (every node and property a real project has).
//
// What the stock format cannot hold (PLUGIN tracks, freesp16's own settings, locks without a stock slot, samples not
// on the stock disk, the arranger whose record layout is not confirmed) is in the report. Its items read
// "path: the model's value → what the file got (rule; evidence)". Pure (no file access). Worker threads only.
#pragma once

#include "model/Project.h"
#include "services/interop/sp16/Importer.h"
#include "services/interop/sp16/MigrationReport.h"
#include "services/interop/sp16/ValueTreeCodec.h"

#include <cstddef>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace services::interop::sp16
{
struct ExportOptions
{
    // How the original was imported (its sample resolver): the reference import must see the samples as the
    // project's import did, or every resolved sample reads as an edit.
    ImportOptions reimport;
    // The stock URL of a pool sample ("$Ext0/%Smp/…"); nullopt: not on the stock disk (reported, the track gets none).
    // Null: a "sp16:<url>" id gives back its URL; other samples are reported.
    std::function<std::optional<std::string>(const model::SampleRef&)> sampleUrl;
};

struct Exported
{
    Node tree;
    MigrationReport report;
};

// `original`: the stock tree the project was imported from, or null (a project made in freesp16).
Result<Exported> exportTree(const model::Project& project, const Node* original, const ExportOptions& options = {});
// The .prj bytes ("vltrgzip" container); `original`: the original .prj's bytes, or empty.
Result<std::vector<std::byte>> exportPrj(const model::Project& project, std::span<const std::byte> original,
                                         const ExportOptions& options = {}, MigrationReport* report = nullptr);
} // namespace services::interop::sp16
