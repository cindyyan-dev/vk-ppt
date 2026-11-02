#include "platform.h"
#include "state.h"
#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <iterator>
#include <optional>

namespace ppt {

static const char* topologyName(VkPrimitiveTopology topology) {
    switch (topology) {
    case VK_PRIMITIVE_TOPOLOGY_POINT_LIST: return "PointList";
    case VK_PRIMITIVE_TOPOLOGY_LINE_LIST: return "LineList";
    case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP: return "LineStrip";
    case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST: return "TriangleList";
    case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP: return "TriangleStrip";
    case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN: return "TriangleFan";
    case VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY: return "LineList_Adj";
    case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY: return "LineStrip_Adj";
    case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY: return "TriangleList_Adj";
    case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY: return "TriangleStrip_Adj";
    case VK_PRIMITIVE_TOPOLOGY_PATCH_LIST: return "PatchList";
    default: return "unknown";
    }
}

namespace {

struct CsvRow {
    uint64_t frame;
    uint64_t seq;
    VkCommandBuffer buffer;
    const DrawRecord& draw;
};

struct CsvColumn {
    const char* name;
    void (*write)(FILE* file, const CsvRow& row);
};

} // namespace

static void writeOptional(FILE* file, const std::optional<uint64_t>& value) {
    if (value) {
        std::fprintf(file, "%" PRIu64, *value);
    }
}

template <typename Handle> static void writeHandle(FILE* file, Handle handle) {
    if (handle != VK_NULL_HANDLE) {
        std::fprintf(file, "0x%" PRIxPTR, reinterpret_cast<uintptr_t>(handle));
    }
}

static void writeText(FILE* file, const std::string& text) {
    if (text.find_first_of(",\"\r\n") == std::string::npos) {
        std::fputs(text.c_str(), file);
        return;
    }
    std::fputc('"', file);
    for (char c : text) {
        if (c == '"') {
            std::fputc('"', file);
        }
        std::fputc(c, file);
    }
    std::fputc('"', file);
}

static const CsvColumn kColumns[] = {
    {"frame", [](FILE* file, const CsvRow& row) { std::fprintf(file, "%" PRIu64, row.frame); }},
    {"seq", [](FILE* file, const CsvRow& row) { std::fprintf(file, "%" PRIu64, row.seq); }},
    {"cb", [](FILE* file, const CsvRow& row) {
        std::fprintf(file, "0x%" PRIxPTR, reinterpret_cast<uintptr_t>(row.buffer));
    }},
    {"api", [](FILE* file, const CsvRow& row) {
        const auto& draw = row.draw;
        std::fputs(draw.indirect ? (draw.indexed ? "drawIndexedIndirect" : "drawIndirect")
                                 : (draw.indexed ? "drawIndexed" : "draw"), file);
    }},
    {"pipeline", [](FILE* file, const CsvRow& row) { writeHandle(file, row.draw.pipeline); }},
    {"topology", [](FILE* file, const CsvRow& row) { std::fputs(topologyName(row.draw.topology), file); }},
    {"ib", [](FILE* file, const CsvRow& row) {
        if (row.draw.indexed) {
            writeHandle(file, row.draw.indexBuffer);
        }
    }},
    {"ib_off", [](FILE* file, const CsvRow& row) {
        if (row.draw.indexed && row.draw.indexBuffer) {
            std::fprintf(file, "%" PRIu64, row.draw.indexOffset);
        }
    }},
    {"first_index", [](FILE* file, const CsvRow& row) { writeOptional(file, row.draw.firstIndex); }},
    {"count", [](FILE* file, const CsvRow& row) { writeOptional(file, row.draw.count); }},
    {"instances", [](FILE* file, const CsvRow& row) { writeOptional(file, row.draw.instances); }},
    {"draw_count", [](FILE* file, const CsvRow& row) { std::fprintf(file, "%u", row.draw.drawCount); }},
    {"prims_arith", [](FILE* file, const CsvRow& row) { writeOptional(file, row.draw.primitives); }},
    {"occl_samples", [](FILE* file, const CsvRow& row) { writeOptional(file, row.draw.visibleSamples); }},
    {"rp", [](FILE* file, const CsvRow& row) { writeOptional(file, row.draw.pass); }},
    {"subpass", [](FILE* file, const CsvRow& row) { writeOptional(file, row.draw.subpass); }},
    {"rp_colors", [](FILE* file, const CsvRow& row) {
        if (row.draw.subpassInfo) {
            std::fprintf(file, "%" PRIu32, row.draw.subpassInfo->colors);
        }
    }},
    {"rp_depth", [](FILE* file, const CsvRow& row) {
        if (row.draw.subpassInfo) {
            std::fputc(row.draw.subpassInfo->depth ? '1' : '0', file);
        }
    }},
    {"rp_samples", [](FILE* file, const CsvRow& row) {
        if (row.draw.subpassInfo) {
            writeOptional(file, row.draw.subpassInfo->samples);
        }
    }},
    {"rp_w", [](FILE* file, const CsvRow& row) {
        if (row.draw.extent) {
            std::fprintf(file, "%" PRIu32, row.draw.extent->width);
        }
    }},
    {"rp_h", [](FILE* file, const CsvRow& row) {
        if (row.draw.extent) {
            std::fprintf(file, "%" PRIu32, row.draw.extent->height);
        }
    }},
    {"label", [](FILE* file, const CsvRow& row) { writeText(file, row.draw.label); }},
    {"path", [](FILE* file, const CsvRow& row) { writeText(file, row.draw.labelPath); }},
};

// One row for each draw command in the captured frame, in the order the GPU receives them.
// A value the layer cannot work out is left empty.
// So a 0 in the CSV is always a real zero.
void writeCsv(std::vector<CapturedBuffer>& buffers, uint64_t frame) {
    std::stable_sort(buffers.begin(), buffers.end(),
        [](const CapturedBuffer& a, const CapturedBuffer& b) { return a.submitSerial < b.submitSerial; });
    std::string dir = platform::outputDir();
    if (dir.empty()) {
        platform::logError("frame %" PRIu64 ": no writable output directory", frame);
        return;
    }
    std::string path = dir + "/ppt_frame" + std::to_string(frame) + ".csv";
    FILE* file = std::fopen(path.c_str(), "w");
    if (!file) {
        platform::logError("frame %" PRIu64 ": cannot open %s", frame, path.c_str());
        return;
    }
    for (size_t i = 0; i < std::size(kColumns); ++i) {
        if (i) {
            std::fputc(',', file);
        }
        std::fputs(kColumns[i].name, file);
    }
    std::fputc('\n', file);
    uint64_t seq = 0;
    bool complete = true;
    for (const auto& captured : buffers) {
        complete = complete && captured.complete;
        for (const auto& draw : captured.draws) {
            CsvRow row{frame, seq++, captured.buffer, draw};
            for (size_t i = 0; i < std::size(kColumns); ++i) {
                if (i) {
                    std::fputc(',', file);
                }
                kColumns[i].write(file, row);
            }
            std::fputc('\n', file);
        }
    }
    bool written = !std::ferror(file);
    written = std::fclose(file) == 0 && written;
    if (!written) {
        platform::logError("frame %" PRIu64 ": failed to write %s", frame, path.c_str());
        return;
    }
    platform::logInfo("frame %" PRIu64 ": wrote %" PRIu64 " draws to %s%s", frame, seq, path.c_str(),
        complete ? "" : " (some draws were dropped: out of memory)");
}

}
