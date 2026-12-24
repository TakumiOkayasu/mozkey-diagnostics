#pragma once

#include "Recording.hpp"

#include <functional>

namespace mozkey::manual::detail {

namespace fs = std::filesystem;
using Monitor = std::function<void(const fs::path &)>;

void Inspect(const fs::path &root, Action action);
void Record(const fs::path &root, const Request &request, const Monitor &monitor);
bool StopRequested(const fs::path &folder);
fs::path Active(const fs::path &root);
void Append(const fs::path &folder, const archive::Entry &entry);
void SaveSnapshot(const fs::path &root, const archive::Entry &entry, bool encrypt);

} // namespace mozkey::manual::detail
