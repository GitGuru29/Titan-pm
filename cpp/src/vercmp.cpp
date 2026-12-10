#include "../include/titanpkg/vercmp.hpp"

#include <cctype>
#include <vector>

namespace titanpkg {

namespace {

inline bool is_ascii_alnum(char c) {
    unsigned char u = static_cast<unsigned char>(c);
    return u < 128 && std::isalnum(u);
}

inline bool is_ascii_alpha(char c) {
    unsigned char u = static_cast<unsigned char>(c);
    return u < 128 && std::isalpha(u);
}

inline bool is_ascii_digit(char c) {
    unsigned char u = static_cast<unsigned char>(c);
    return u < 128 && std::isdigit(u);
}

int sep_rank(char c) {
    if (c == '.') return 0;
    if (c == '+') return 1;
    if (c == '_') return 2;
    return static_cast<unsigned char>(c);
}

int compare_seps(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return a.size() < b.size() ? -1 : 1;
    for (std::size_t i = 0; i < a.size(); ++i) {
        int ra = sep_rank(a[i]);
        int rb = sep_rank(b[i]);
        if (ra != rb) return ra < rb ? -1 : 1;
    }
    return 0;
}

int rpmvercmp(const std::string& a, const std::string& b) {
    if (a == b) return 0;
    const std::size_t len_a = a.size();
    const std::size_t len_b = b.size();
    std::size_t one = 0;
    std::size_t two = 0;

    while (one < len_a || two < len_b) {
        bool a_tilde = one < len_a && a[one] == '~';
        bool b_tilde = two < len_b && b[two] == '~';
        if (a_tilde || b_tilde) {
            if (!a_tilde) return 1;
            if (!b_tilde) return -1;
            ++one;
            ++two;
            continue;
        }

        bool a_caret = one < len_a && a[one] == '^';
        bool b_caret = two < len_b && b[two] == '^';
        if (a_caret || b_caret) {
            if (one >= len_a) return -1;
            if (two >= len_b) return 1;
            if (!a_caret) return 1;
            if (!b_caret) return -1;
            ++one;
            ++two;
            continue;
        }

        std::size_t sep_a_start = one;
        std::size_t sep_b_start = two;
        while (one < len_a && !is_ascii_alnum(a[one]) && a[one] != '~' && a[one] != '^') ++one;
        while (two < len_b && !is_ascii_alnum(b[two]) && b[two] != '~' && b[two] != '^') ++two;

        if ((one < len_a && (a[one] == '~' || a[one] == '^')) ||
            (two < len_b && (b[two] == '~' || b[two] == '^'))) {
            continue;
        }

        if (!(one < len_a && two < len_b)) break;

        std::string sep_a = a.substr(sep_a_start, one - sep_a_start);
        std::string sep_b = b.substr(sep_b_start, two - sep_b_start);
        if (sep_a != sep_b) {
            return compare_seps(sep_a, sep_b);
        }

        std::size_t ptr1 = one;
        std::size_t ptr2 = two;
        bool is_num = false;
        if (is_ascii_digit(a[ptr1])) {
            while (ptr1 < len_a && is_ascii_digit(a[ptr1])) ++ptr1;
            while (ptr2 < len_b && is_ascii_digit(b[ptr2])) ++ptr2;
            is_num = true;
        } else {
            while (ptr1 < len_a && is_ascii_alpha(a[ptr1])) ++ptr1;
            while (ptr2 < len_b && is_ascii_alpha(b[ptr2])) ++ptr2;
            is_num = false;
        }

        std::string seg1 = a.substr(one, ptr1 - one);
        std::string seg2 = b.substr(two, ptr2 - two);

        if (seg1.empty()) return -1;
        if (seg2.empty()) return is_num ? 1 : -1;

        if (is_num) {
            std::size_t z1 = 0;
            while (z1 < seg1.size() && seg1[z1] == '0') ++z1;
            seg1.erase(0, z1);
            std::size_t z2 = 0;
            while (z2 < seg2.size() && seg2[z2] == '0') ++z2;
            seg2.erase(0, z2);
            if (seg1.size() > seg2.size()) return 1;
            if (seg2.size() > seg1.size()) return -1;
        }

        if (seg1 != seg2) return seg1 < seg2 ? -1 : 1;

        one = ptr1;
        two = ptr2;
    }

    if (one >= len_a && two >= len_b) return 0;
    return one >= len_a ? -1 : 1;
}

}  // namespace

std::tuple<std::string, std::string, std::optional<std::string>> parse_evr(const std::string& evr) {
    std::size_t idx = 0;
    while (idx < evr.size() && is_ascii_digit(evr[idx])) ++idx;
    std::string epoch = "0";
    std::string rest = evr;
    if (idx < evr.size() && evr[idx] == ':') {
        epoch = idx > 0 ? evr.substr(0, idx) : "0";
        rest = evr.substr(idx + 1);
    }
    std::size_t rel_idx = rest.rfind('-');
    if (rel_idx == std::string::npos) {
        return {epoch, rest, std::nullopt};
    }
    return {epoch, rest.substr(0, rel_idx), rest.substr(rel_idx + 1)};
}

int vercmp(const std::string& a, const std::string& b) {
    if (a == b) return 0;
    auto [ea, va, ra] = parse_evr(a);
    auto [eb, vb, rb] = parse_evr(b);
    int r = rpmvercmp(ea, eb);
    if (r != 0) return r;
    r = rpmvercmp(va, vb);
    if (r != 0) return r;
    if (!ra.has_value() && !rb.has_value()) return 0;
    return rpmvercmp(ra.value_or("0"), rb.value_or("0"));
}

}  // namespace titanpkg
