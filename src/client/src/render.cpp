// src/client/src/render.cpp
#include "client/render.h"

#include <algorithm>
#include <cstdio>

namespace client {

namespace {

// Characters, not bytes: a UTF-8 continuation byte (10xxxxxx) does not start one.
std::size_t displayWidth(const std::string& text) {
    std::size_t width = 0;
    for (unsigned char c : text) {
        if ((c & 0xC0) != 0x80) {
            ++width;
        }
    }
    return width;
}

std::string oneLine(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        switch (c) {
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:   out.push_back(c);
        }
    }
    return out;
}

std::string pad(const std::string& text, std::size_t width, bool right_align) {
    const std::size_t fill = width > displayWidth(text) ? width - displayWidth(text) : 0;
    return right_align ? std::string(fill, ' ') + text : text + std::string(fill, ' ');
}

std::string plural(uint64_t count, const char* singular) {
    return std::to_string(count) + " " + singular + (count == 1 ? "" : "s");
}

std::string lineAt(const std::string& sql, std::size_t line_number) {
    std::size_t line = 1;
    std::size_t start = 0;
    while (line < line_number) {
        const std::size_t newline = sql.find('\n', start);
        if (newline == std::string::npos) {
            return "";
        }
        start = newline + 1;
        ++line;
    }
    const std::size_t end = sql.find('\n', start);
    std::string       text = sql.substr(start, end == std::string::npos ? end : end - start);
    if (!text.empty() && text.back() == '\r') {
        text.pop_back();
    }
    return text;
}

} // namespace

std::string formatDuration(double milliseconds) {
    char buffer[32];
    if (milliseconds >= 1000.0) {
        std::snprintf(buffer, sizeof(buffer), "%.2f s", milliseconds / 1000.0);
    } else if (milliseconds >= 100.0) {
        std::snprintf(buffer, sizeof(buffer), "%.0f ms", milliseconds);
    } else if (milliseconds >= 10.0) {
        std::snprintf(buffer, sizeof(buffer), "%.1f ms", milliseconds);
    } else {
        std::snprintf(buffer, sizeof(buffer), "%.2f ms", milliseconds);
    }
    return buffer;
}

std::string renderTable(const std::vector<Column>&                   columns,
                        const std::vector<std::vector<std::string>>& rows) {
    std::vector<std::string> names;
    for (const auto& column : columns) {
        names.push_back(oneLine(column.name));
    }
    std::vector<std::vector<std::string>> cells;
    cells.reserve(rows.size());
    for (const auto& row : rows) {
        std::vector<std::string> line;
        for (const auto& cell : row) {
            line.push_back(oneLine(cell));
        }
        line.resize(columns.size());
        cells.push_back(std::move(line));
    }

    std::vector<std::size_t> widths;
    for (std::size_t c = 0; c < columns.size(); ++c) {
        std::size_t width = displayWidth(names[c]);
        for (const auto& line : cells) {
            width = std::max(width, displayWidth(line[c]));
        }
        widths.push_back(width);
    }

    std::string out;

    // The header is centred over its column, as psql does.
    out += ' ';
    for (std::size_t c = 0; c < columns.size(); ++c) {
        const std::size_t total = widths[c] - displayWidth(names[c]);
        out += std::string(total / 2, ' ') + names[c] + std::string(total - total / 2, ' ');
        out += c + 1 < columns.size() ? " | " : "";
    }
    while (out.back() == ' ' && out.size() > 1) { // no trailing blanks after the last header
        out.pop_back();
    }
    out += '\n';

    for (std::size_t c = 0; c < columns.size(); ++c) {
        out += std::string(widths[c] + 2, '-');
        out += c + 1 < columns.size() ? "+" : "";
    }
    out += '\n';

    for (const auto& line : cells) {
        out += ' ';
        for (std::size_t c = 0; c < columns.size(); ++c) {
            const bool last = c + 1 == columns.size();
            // No trailing padding on the last left-aligned column.
            if (last && !columns[c].numeric) {
                out += line[c];
            } else {
                out += pad(line[c], widths[c], columns[c].numeric);
            }
            out += last ? "" : " | ";
        }
        out += '\n';
    }
    return out;
}

std::string renderResult(const ResultSet& result) {
    std::string out;
    const std::string time = "(" + formatDuration(result.elapsed_ms) + ")";

    if (result.command_tag == "SELECT") {
        out += renderTable(result.columns, result.rows);
        if (result.truncated) {
            out += "(showing the first " + plural(result.rows.size(), "row") + " of " +
                   std::to_string(result.total_rows) + ") " + time + "\n";
        } else {
            out += "(" + plural(result.rows.size(), "row") + ") " + time + "\n";
        }
    } else if (result.command_tag == "INSERT" || result.command_tag == "UPDATE" ||
               result.command_tag == "DELETE") {
        out += result.command_tag + " " + std::to_string(result.rows_affected) + " " + time + "\n";
    } else {
        out += result.command_tag + " " + time + "\n";
    }

    if (!result.warning.empty()) {
        out += "Warning: " + result.warning + "\n";
    }
    return out;
}

std::string renderError(const StatementError& error, const std::string& sql) {
    std::string out = "Error (" + error.stage + "): ";
    out += error.message;
    if (!error.code.empty() && error.code != "ParseError") {
        out += " [" + error.code + "]";
    }
    out += '\n';

    if (error.has_position && error.line > 0 && error.column > 0) {
        const std::string text = lineAt(sql, error.line);
        if (!text.empty()) {
            const std::string label = "LINE " + std::to_string(error.line) + ": ";
            out += label + text + '\n';

            // Column counts bytes. Keep tabs as tabs so the caret lines up under them,
            // and count a UTF-8 character once.
            std::string padding(label.size(), ' ');
            const std::size_t limit = std::min(error.column - 1, text.size());
            for (std::size_t i = 0; i < limit; ++i) {
                const unsigned char c = static_cast<unsigned char>(text[i]);
                if (c == '\t') {
                    padding.push_back('\t');
                } else if ((c & 0xC0) != 0x80) {
                    padding.push_back(' ');
                }
            }
            out += padding + "^\n";
        }
    }
    return out;
}

std::string renderTableList(const std::vector<TableDescription>& tables) {
    if (tables.empty()) {
        return "No tables.\n";
    }
    std::string out;
    for (const auto& table : tables) {
        out += table.name + " (";
        for (std::size_t i = 0; i < table.columns.size(); ++i) {
            out += (i == 0 ? "" : ", ") + table.columns[i].name + " " + table.columns[i].typeText();
        }
        out += ")\n";
    }
    return out;
}

std::string renderTableDescription(const TableDescription& table) {
    std::vector<Column>                   columns{{"column", "VARCHAR", 0, false},
                                                  {"type", "VARCHAR", 0, false}};
    std::vector<std::vector<std::string>> rows;
    for (const auto& column : table.columns) {
        rows.push_back({column.name, column.typeText()});
    }
    return "Table \"" + table.name + "\"\n" + renderTable(columns, rows);
}

} // namespace client
