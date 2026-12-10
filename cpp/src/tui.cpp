#include "../include/titanpkg/tui.hpp"

#include <algorithm>
#include <clocale>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <sys/wait.h>
#include <unistd.h>

#include <ncurses.h>

#include "../include/titanpkg/db.hpp"
#include "../include/titanpkg/repo.hpp"
#include "../include/titanpkg/transaction.hpp"
#include "../include/titanpkg/util.hpp"
#include "../include/titanpkg/vercmp.hpp"

namespace fs = std::filesystem;

namespace titanpkg {

namespace {

enum ColorPair : short {
    CP_NORMAL = 1,
    CP_HEADER = 2,
    CP_ACCENT = 3,
    CP_GREEN = 4,
    CP_YELLOW = 5,
    CP_RED = 6,
    CP_DIM = 7,
    CP_SELECTED = 8,
};

struct PackageRow {
    std::string name;
    const InstalledPackage* installed = nullptr;
    const AvailablePackage* latest = nullptr;
    std::vector<std::string> versions;
    bool is_protected = false;

    std::string status() const {
        if (installed && latest) {
            return vercmp(latest->metadata.version, installed->version) > 0 ? "upgradable" : "installed";
        }
        if (installed) return "local";
        return "available";
    }

    std::string display_version() const {
        if (status() == "upgradable" && installed && latest) {
            return installed->version + " -> " + latest->metadata.version;
        }
        if (installed) return installed->version;
        if (latest) return latest->metadata.version;
        return "-";
    }

    std::string description() const {
        if (latest && !latest->metadata.description.empty()) return latest->metadata.description;
        if (installed) return "Installed locally (" + installed->repo + ")";
        return "";
    }
};

void safe_add(int y, int x, const std::string& text, int attr = A_NORMAL, int max_w = -1) {
    int h = 0, w = 0;
    getmaxyx(stdscr, h, w);
    if (y < 0 || y >= h || x >= w) return;
    int avail = (max_w < 0) ? (w - x) : std::min(max_w, w - x);
    if (y == h - 1 && x + avail >= w) avail = w - x - 1;
    if (avail <= 0) return;
    std::string clipped = text.substr(0, static_cast<std::size_t>(avail));
    attron(attr);
    mvaddnstr(y, x, clipped.c_str(), avail);
    attroff(attr);
}

void draw_box(int y, int x, int h, int w, const std::string& title, int border_attr, int title_attr) {
    if (h < 2 || w < 4) return;
    std::string top = "+";
    top.append(static_cast<std::size_t>(w - 2), '-');
    top.push_back('+');
    safe_add(y, x, top, border_attr);
    for (int r = y + 1; r < y + h - 1; ++r) {
        safe_add(r, x, "|", border_attr);
        safe_add(r, x + w - 1, "|", border_attr);
    }
    safe_add(y + h - 1, x, top, border_attr);
    if (!title.empty() && w > 6) {
        std::string label = " " + title + " ";
        safe_add(y, x + 2, label, title_attr, w - 4);
    }
}

int run_interactive_subcommand(const std::vector<std::string>& argv) {
    def_prog_mode();
    endwin();
    std::cout << "\n\033[1;36m==> Running:";
    for (const auto& a : argv) std::cout << " " << a;
    std::cout << "\033[0m\n" << std::flush;

    pid_t pid = ::fork();
    int rc = 1;
    if (pid == 0) {
        std::vector<char*> c_argv;
        c_argv.reserve(argv.size() + 1);
        for (const auto& s : argv) c_argv.push_back(const_cast<char*>(s.c_str()));
        c_argv.push_back(nullptr);
        ::execvp(c_argv[0], c_argv.data());
        _exit(127);
    } else if (pid > 0) {
        int status = 0;
        while (::waitpid(pid, &status, 0) < 0) {}
        if (WIFEXITED(status)) rc = WEXITSTATUS(status);
    }
    std::cout << "\n\033[2mPress Enter to return to tpac-tui...\033[0m" << std::flush;
    std::string dummy;
    std::getline(std::cin, dummy);
    reset_prog_mode();
    refresh();
    return rc;
}

}  // namespace

int run_tui(
    const Config& config,
    const std::vector<RepoConfig>& repos,
    const std::string& self_exe,
    const std::optional<std::string>& root_arg,
    const std::optional<std::string>& config_arg,
    bool offline) {
    std::setlocale(LC_ALL, "");
    initscr();
    cbreak();
    noecho();
    keypad(stdscr, TRUE);
    curs_set(0);
    timeout(250);

    if (has_colors()) {
        start_color();
        use_default_colors();
        init_pair(CP_NORMAL, -1, -1);
        init_pair(CP_HEADER, COLOR_BLACK, COLOR_CYAN);
        init_pair(CP_ACCENT, COLOR_CYAN, -1);
        init_pair(CP_GREEN, COLOR_GREEN, -1);
        init_pair(CP_YELLOW, COLOR_YELLOW, -1);
        init_pair(CP_RED, COLOR_RED, -1);
        init_pair(CP_DIM, COLOR_WHITE, -1);
        init_pair(CP_SELECTED, COLOR_BLACK, COLOR_BLUE);
    }

    static constexpr const char* kTabs[] = {"All", "Installed", "Upgradable", "History", "Doctor"};
    int active_tab = 0;
    int selected = 0;
    int scroll = 0;
    bool search_mode = false;
    bool show_files = false;
    std::string query;
    std::string status_msg = "Ready  (C++20 native tpac-tui)";

    Database db;
    MergedCatalog catalog;
    AuditLogResult audit;
    std::vector<PackageRow> all_rows;

    auto reload_data = [&]() {
        db = load_db(config.paths, config.arch);
        catalog = load_catalog(config, repos);
        audit = read_and_verify_audit_log(config.paths.log_file());
        all_rows.clear();

        std::set<std::string> names;
        for (const auto& [n, _] : db.packages) names.insert(n);
        for (const auto& [n, _] : catalog.packages) names.insert(n);
        for (const auto& n : names) {
            PackageRow r;
            r.name = n;
            r.installed = db.get(n);
            if (const auto* s = catalog.get(n)) {
                r.latest = &s->get_latest();
                r.versions = s->sorted_versions();
            }
            r.is_protected = config.is_protected(n);
            all_rows.push_back(std::move(r));
        }
    };

    auto build_cmd = [&](const std::vector<std::string>& sub_args, bool needs_root) {
        std::vector<std::string> cmd;
        bool is_real_root_target = (!root_arg.has_value() || *root_arg == "/");
        if (needs_root && is_real_root_target && ::geteuid() != 0) {
            cmd.push_back("sudo");
        }
        cmd.push_back(self_exe);
        if (root_arg.has_value()) {
            cmd.push_back("--root");
            cmd.push_back(*root_arg);
        }
        if (config_arg.has_value()) {
            cmd.push_back("--config");
            cmd.push_back(*config_arg);
        }
        if (offline) cmd.push_back("--offline");
        for (const auto& a : sub_args) cmd.push_back(a);
        return cmd;
    };

    reload_data();

    bool running = true;
    while (running) {
        int h = 0, w = 0;
        getmaxyx(stdscr, h, w);
        erase();

        // Filter visible rows
        std::vector<const PackageRow*> filtered;
        std::string lq = to_lower(query);
        int count_inst = 0, count_upg = 0;
        for (const auto& r : all_rows) {
            std::string st = r.status();
            if (r.installed) ++count_inst;
            if (st == "upgradable") ++count_upg;
            if (active_tab == 1 && !r.installed) continue;
            if (active_tab == 2 && st != "upgradable") continue;
            if (!lq.empty()) {
                std::string hay = to_lower(r.name + " " + r.description());
                if (hay.find(lq) == std::string::npos) continue;
            }
            filtered.push_back(&r);
        }

        int list_len = (active_tab < 3) ? static_cast<int>(filtered.size())
                       : (active_tab == 3 ? static_cast<int>(audit.entries.size()) : 1);
        if (selected >= list_len) selected = std::max(0, list_len - 1);
        if (selected < 0) selected = 0;

        // Top header bar
        std::string hdr = " ARCHTITAN OS  tpac-tui " + std::string(VERSION) +
                          "  |  " + std::to_string(all_rows.size()) + " pkgs (" +
                          std::to_string(count_inst) + " installed, " +
                          std::to_string(count_upg) + " upgradable)";
        if (static_cast<int>(hdr.size()) < w) hdr.append(static_cast<std::size_t>(w - hdr.size()), ' ');
        safe_add(0, 0, hdr, COLOR_PAIR(CP_HEADER) | A_BOLD, w);

        // Tabs & Search bar
        int tx = 1;
        for (int i = 0; i < 5; ++i) {
            std::string label = " " + std::to_string(i + 1) + ":" + kTabs[i] + " ";
            int attr = (i == active_tab) ? (COLOR_PAIR(CP_SELECTED) | A_BOLD) : COLOR_PAIR(CP_ACCENT);
            safe_add(1, tx, label, attr);
            tx += static_cast<int>(label.size()) + 1;
        }
        std::string search_lbl = search_mode ? (" /" + query + "_") : (query.empty() ? " [/ search]" : (" /" + query));
        if (tx + 4 < w) {
            safe_add(1, std::max(tx, w - static_cast<int>(search_lbl.size()) - 2), search_lbl,
                     search_mode ? (COLOR_PAIR(CP_YELLOW) | A_BOLD) : COLOR_PAIR(CP_DIM));
        }

        int body_y = 2;
        int body_h = std::max(4, h - 4);

        if (active_tab < 3) {
            int left_w = std::max(28, (w * 54) / 100);
            int right_x = left_w;
            int right_w = w - left_w;

            draw_box(body_y, 0, body_h, left_w, std::string(kTabs[active_tab]) + " (" + std::to_string(filtered.size()) + ")",
                     COLOR_PAIR(CP_ACCENT), COLOR_PAIR(CP_ACCENT) | A_BOLD);
            draw_box(body_y, right_x, body_h, right_w, show_files ? "Owned Files (f)" : "Package Details",
                     COLOR_PAIR(CP_ACCENT), COLOR_PAIR(CP_ACCENT) | A_BOLD);

            int inner_h = body_h - 2;
            if (selected < scroll) scroll = selected;
            if (selected >= scroll + inner_h) scroll = selected - inner_h + 1;

            if (filtered.empty()) {
                safe_add(body_y + 2, 2, "No packages match current filter.", COLOR_PAIR(CP_DIM), left_w - 4);
            } else {
                for (int row = 0; row < inner_h && (scroll + row) < static_cast<int>(filtered.size()); ++row) {
                    int idx = scroll + row;
                    const auto* pr = filtered[static_cast<std::size_t>(idx)];
                    std::string st = pr->status();
                    std::string badge = (st == "upgradable") ? "[UPG]"
                                      : (st == "installed" || st == "local") ? "[INS]" : "[   ]";
                    std::string line = badge + " " + pr->name;
                    std::string ver = pr->display_version();
                    int inner_w = left_w - 3;
                    if (static_cast<int>(line.size() + ver.size() + 2) < inner_w) {
                        line.append(static_cast<std::size_t>(inner_w - line.size() - ver.size()), ' ');
                        line += ver;
                    }
                    int attr = (idx == selected) ? (COLOR_PAIR(CP_SELECTED) | A_BOLD)
                             : (st == "upgradable" ? COLOR_PAIR(CP_YELLOW)
                                : (pr->installed ? COLOR_PAIR(CP_GREEN) : COLOR_PAIR(CP_NORMAL)));
                    safe_add(body_y + 1 + row, 2, line, attr, left_w - 3);
                }
            }

            // Right details pane
            if (!filtered.empty() && selected < static_cast<int>(filtered.size())) {
                const auto* pr = filtered[static_cast<std::size_t>(selected)];
                int ry = body_y + 1;
                int rw = right_w - 4;
                if (!show_files) {
                    safe_add(ry++, right_x + 2, pr->name + (pr->is_protected ? "  [PROTECTED]" : ""),
                             COLOR_PAIR(CP_ACCENT) | A_BOLD, rw);
                    safe_add(ry++, right_x + 2, "Status:      " + pr->status(), COLOR_PAIR(CP_NORMAL), rw);
                    safe_add(ry++, right_x + 2, "Version:     " + pr->display_version(), COLOR_PAIR(CP_NORMAL), rw);
                    if (pr->installed) {
                        safe_add(ry++, right_x + 2, "Installed:   " + pr->installed->version + " (" + pr->installed->reason + ")",
                                 COLOR_PAIR(CP_GREEN), rw);
                        safe_add(ry++, right_x + 2, "Files:       " + std::to_string(pr->installed->files.size()),
                                 COLOR_PAIR(CP_NORMAL), rw);
                    }
                    if (pr->latest) {
                        safe_add(ry++, right_x + 2, "Repository:  " + pr->latest->repo, COLOR_PAIR(CP_NORMAL), rw);
                        safe_add(ry++, right_x + 2, "Download:    " + format_size(pr->latest->size), COLOR_PAIR(CP_NORMAL), rw);
                        safe_add(ry++, right_x + 2, "InstalledSz: " + format_size(pr->latest->metadata.installed_size),
                                 COLOR_PAIR(CP_NORMAL), rw);
                        if (!pr->latest->metadata.depends.empty()) {
                            std::string deps;
                            for (const auto& d : pr->latest->metadata.depends) {
                                if (!deps.empty()) deps += ", ";
                                deps += d.to_string();
                            }
                            safe_add(ry++, right_x + 2, "Depends:     " + deps, COLOR_PAIR(CP_NORMAL), rw);
                        }
                    }
                    ++ry;
                    std::string desc = pr->description();
                    if (!desc.empty() && ry < body_y + body_h - 1) {
                        safe_add(ry++, right_x + 2, "Description:", COLOR_PAIR(CP_ACCENT), rw);
                        for (std::size_t p = 0; p < desc.size() && ry < body_y + body_h - 1; p += static_cast<std::size_t>(std::max(10, rw))) {
                            safe_add(ry++, right_x + 2, desc.substr(p, static_cast<std::size_t>(std::max(10, rw))),
                                     COLOR_PAIR(CP_NORMAL), rw);
                        }
                    }
                } else {
                    if (!pr->installed) {
                        safe_add(ry, right_x + 2, "Package is not installed.", COLOR_PAIR(CP_DIM), rw);
                    } else {
                        for (std::size_t fi = 0; fi < pr->installed->files.size() && ry < body_y + body_h - 1; ++fi) {
                            safe_add(ry++, right_x + 2, "/" + pr->installed->files[fi].path, COLOR_PAIR(CP_NORMAL), rw);
                        }
                    }
                }
            }
        } else if (active_tab == 3) {
            std::string title = std::string("Audit History (") + (audit.valid ? "CHAIN OK" : "TAMPERED!") + ")";
            draw_box(body_y, 0, body_h, w, title,
                     audit.valid ? COLOR_PAIR(CP_GREEN) : COLOR_PAIR(CP_RED),
                     (audit.valid ? COLOR_PAIR(CP_GREEN) : COLOR_PAIR(CP_RED)) | A_BOLD);
            int inner_h = body_h - 2;
            if (audit.entries.empty()) {
                safe_add(body_y + 2, 2, "No transactions recorded yet in " + config.paths.log_file().string(),
                         COLOR_PAIR(CP_DIM), w - 4);
            } else {
                for (int row = 0; row < inner_h && row < static_cast<int>(audit.entries.size()); ++row) {
                    const auto& e = audit.entries[audit.entries.size() - 1 - static_cast<std::size_t>(row)];
                    std::string ln = e.timestamp + "  [" + e.action + "]  " + e.package + " (" + e.detail + ")";
                    safe_add(body_y + 1 + row, 2, ln, COLOR_PAIR(CP_NORMAL), w - 4);
                }
            }
        } else {
            draw_box(body_y, 0, body_h, w, "System Diagnostics (Doctor)", COLOR_PAIR(CP_ACCENT), COLOR_PAIR(CP_ACCENT) | A_BOLD);
            int ry = body_y + 1;
            Keyring kr(config.paths);
            auto keys = kr.list_keys();
            safe_add(ry++, 2, "Engine:       C++20 native (" + std::string(VERSION) + ")", COLOR_PAIR(CP_GREEN), w - 4);
            safe_add(ry++, 2, "Root:         " + config.paths.root.string(), COLOR_PAIR(CP_NORMAL), w - 4);
            safe_add(ry++, 2, "Installed DB: " + config.paths.installed_db_path().string() +
                                  " (" + std::to_string(db.packages.size()) + " packages)", COLOR_PAIR(CP_NORMAL), w - 4);
            safe_add(ry++, 2, "SigLevel:     " + config.siglevel, COLOR_PAIR(CP_NORMAL), w - 4);
            safe_add(ry++, 2, "GPG Keyring:  " + config.paths.keyring_path.string() +
                                  " (" + std::to_string(keys.size()) + " trusted key(s))",
                     keys.empty() ? COLOR_PAIR(CP_YELLOW) : COLOR_PAIR(CP_GREEN), w - 4);
            safe_add(ry++, 2, "Audit Log:    " + std::string(audit.valid ? "VALID" : audit.error.value_or("INVALID")),
                     audit.valid ? COLOR_PAIR(CP_GREEN) : COLOR_PAIR(CP_RED), w - 4);
            ++ry;
            safe_add(ry++, 2, "Enabled Repositories:", COLOR_PAIR(CP_ACCENT) | A_BOLD, w - 4);
            for (const auto& r : enabled_repos(repos)) {
                if (ry >= body_y + body_h - 1) break;
                safe_add(ry++, 4, r.name + " -> " + (r.servers.empty() ? "(none)" : r.servers.front()) +
                                      " [sig=" + r.siglevel + "]", COLOR_PAIR(CP_NORMAL), w - 6);
            }
        }

        // Status & Footer keybinds
        safe_add(h - 2, 1, status_msg, COLOR_PAIR(CP_ACCENT), w - 2);
        safe_add(h - 1, 1, "j/k:Nav  1-5/Tab:Tabs  /:Search  i:Install  r:Remove  u:Upgrade(-Syu)  s:Sync  v:Verify  f:Files  q:Quit",
                 COLOR_PAIR(CP_DIM), w - 2);
        refresh();

        int ch = getch();
        if (ch == ERR) continue;

        if (search_mode) {
            if (ch == 27 || ch == '\n' || ch == KEY_ENTER) {
                search_mode = false;
            } else if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
                if (!query.empty()) query.pop_back();
                selected = 0;
                scroll = 0;
            } else if (ch >= 32 && ch < 127) {
                query.push_back(static_cast<char>(ch));
                selected = 0;
                scroll = 0;
            }
            continue;
        }

        switch (ch) {
            case 'q':
            case 'Q':
                running = false;
                break;
            case '/':
                search_mode = true;
                break;
            case 27:  // Escape clears search
                query.clear();
                selected = 0;
                scroll = 0;
                break;
            case '\t':
                active_tab = (active_tab + 1) % 5;
                selected = 0;
                scroll = 0;
                break;
            case '1': case '2': case '3': case '4': case '5':
                active_tab = ch - '1';
                selected = 0;
                scroll = 0;
                break;
            case 'j':
            case KEY_DOWN:
                if (selected + 1 < list_len) ++selected;
                break;
            case 'k':
            case KEY_UP:
                if (selected > 0) --selected;
                break;
            case 'g':
                selected = 0;
                scroll = 0;
                break;
            case 'G':
                selected = std::max(0, list_len - 1);
                break;
            case 'f':
                show_files = !show_files;
                break;
            case 's': {
                int rc = run_interactive_subcommand(build_cmd({"-Sy"}, true));
                reload_data();
                status_msg = (rc == 0) ? "Repositories synchronized." : "Sync failed (exit " + std::to_string(rc) + ")";
                break;
            }
            case 'u': {
                int rc = run_interactive_subcommand(build_cmd({"-Syu"}, true));
                reload_data();
                status_msg = (rc == 0) ? "System upgrade finished." : "Upgrade failed (exit " + std::to_string(rc) + ")";
                break;
            }
            case 'i':
            case '\n':
            case KEY_ENTER:
                if (active_tab < 3 && selected < static_cast<int>(filtered.size())) {
                    const auto* pr = filtered[static_cast<std::size_t>(selected)];
                    if (!pr->latest) {
                        status_msg = pr->name + " is not available in synced repositories.";
                    } else {
                        int rc = run_interactive_subcommand(build_cmd({"-S", pr->name}, true));
                        reload_data();
                        status_msg = (rc == 0) ? ("Installed/upgraded " + pr->name) : ("Failed to install " + pr->name);
                    }
                }
                break;
            case 'r':
                if (active_tab < 3 && selected < static_cast<int>(filtered.size())) {
                    const auto* pr = filtered[static_cast<std::size_t>(selected)];
                    if (!pr->installed) {
                        status_msg = pr->name + " is not installed.";
                    } else if (pr->is_protected) {
                        status_msg = "Refusing to remove protected core package: " + pr->name;
                    } else {
                        int rc = run_interactive_subcommand(build_cmd({"-R", pr->name}, true));
                        reload_data();
                        status_msg = (rc == 0) ? ("Removed " + pr->name) : ("Failed to remove " + pr->name);
                    }
                }
                break;
            case 'v': {
                std::vector<std::string> args = {"-Qk"};
                if (active_tab < 3 && selected < static_cast<int>(filtered.size()) &&
                    filtered[static_cast<std::size_t>(selected)]->installed) {
                    args.push_back(filtered[static_cast<std::size_t>(selected)]->name);
                }
                int rc = run_interactive_subcommand(build_cmd(args, false));
                status_msg = (rc == 0) ? "Verification passed (all SHA-256 hashes match)." : "Verification found issues.";
                break;
            }
            default:
                break;
        }
    }

    endwin();
    return 0;
}

}  // namespace titanpkg
