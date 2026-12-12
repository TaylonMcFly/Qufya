#include "broker/executors/fs_exec.hpp"

#include <filesystem>
#include <fstream>
#include <sstream>

namespace aidu::broker {

namespace {

std::string extract_json_field(const std::string& json, const std::string& key) {
    std::string needle = "\"" + key + "\"";
    auto pos = json.find(needle);
    if (pos == std::string::npos) return {};
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return {};
    pos = json.find('"', pos);
    if (pos == std::string::npos) return {};
    ++pos;
    std::string out;
    while (pos < json.size() && json[pos] != '"') {
        if (json[pos] == '\\' && pos + 1 < json.size()) {
            ++pos;
            switch (json[pos]) {
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                default: out.push_back(json[pos]); break;
            }
        } else {
            out.push_back(json[pos]);
        }
        ++pos;
    }
    return out;
}

} // namespace

ExecResult execute_fs_action(const std::string& action_type,
                             const std::string& target,
                             const std::string& args_json) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path p(target);

    if (action_type == "fs.read") {
        std::ifstream ifs(p, std::ios::binary);
        if (!ifs) return {1, "", "cannot open file: " + target};
        std::ostringstream oss;
        oss << ifs.rdbuf();
        return {0, oss.str(), ""};
    }
    if (action_type == "fs.list") {
        if (!fs::is_directory(p, ec)) return {1, "", "not a directory: " + target};
        std::ostringstream oss;
        for (const auto& entry : fs::directory_iterator(p, ec)) {
            oss << entry.path().filename().string()
                << (entry.is_directory() ? "/" : "") << "\n";
        }
        return {0, oss.str(), ""};
    }
    if (action_type == "fs.write") {
        if (!p.parent_path().empty()) fs::create_directories(p.parent_path(), ec);
        std::string content = extract_json_field(args_json, "content");
        std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
        if (!ofs) return {1, "", "cannot write file: " + target};
        ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
        ofs.flush();
        if (!ofs.good()) return {1, "", "write flush failed"};
        return {0, "wrote " + std::to_string(content.size()) + " bytes", ""};
    }
    if (action_type == "fs.delete") {
        bool removed = fs::remove(p, ec);
        if (ec || !removed) return {1, "", "remove failed: " + ec.message()};
        return {0, "deleted", ""};
    }
    return {1, "", "unknown fs action: " + action_type};
}

} // namespace aidu::broker
