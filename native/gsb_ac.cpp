#include <cstdint>
#include <cstring>
#include <deque>
#include <vector>

extern "C" {

typedef void (*gsb_emit_fn)(uint32_t literal_id, uint64_t start, uint64_t end, void *user_data);

struct GsbEdge {
    uint8_t byte;
    int32_t child;
};

struct GsbNode {
    std::vector<GsbEdge> edges;
    int32_t fail = 0;
    int32_t output_link = -1;
    int32_t terminal = -1;
    uint32_t depth = 0;
};

struct GsbAc {
    std::vector<GsbNode> nodes;
    std::vector<uint64_t> counts;
};

static int32_t find_child(const GsbNode &node, uint8_t byte) {
    for (const GsbEdge &edge : node.edges) {
        if (edge.byte == byte) {
            return edge.child;
        }
    }
    return -1;
}

GsbAc *gsb_ac_new(const uint8_t *const *patterns, const size_t *lengths, uint32_t count) {
    if (patterns == nullptr || lengths == nullptr || count == 0) {
        return nullptr;
    }
    GsbAc *ac = new GsbAc();
    ac->nodes.emplace_back();
    ac->counts.assign(count, 0);

    for (uint32_t id = 0; id < count; ++id) {
        const uint8_t *pattern = patterns[id];
        size_t length = lengths[id];
        int32_t state = 0;
        for (size_t i = 0; i < length; ++i) {
            uint8_t byte = pattern[i];
            int32_t child = find_child(ac->nodes[state], byte);
            if (child < 0) {
                child = static_cast<int32_t>(ac->nodes.size());
                ac->nodes.emplace_back();
                ac->nodes[child].depth = ac->nodes[state].depth + 1;
                ac->nodes[state].edges.push_back(GsbEdge{byte, child});
            }
            state = child;
        }
        ac->nodes[state].terminal = static_cast<int32_t>(id);
    }

    std::deque<int32_t> queue;
    for (const GsbEdge &edge : ac->nodes[0].edges) {
        ac->nodes[edge.child].fail = 0;
        queue.push_back(edge.child);
    }

    while (!queue.empty()) {
        int32_t state = queue.front();
        queue.pop_front();
        for (const GsbEdge &edge : ac->nodes[state].edges) {
            int32_t child = edge.child;
            int32_t failure = ac->nodes[state].fail;
            int32_t next = find_child(ac->nodes[failure], edge.byte);
            while (failure != 0 && next < 0) {
                failure = ac->nodes[failure].fail;
                next = find_child(ac->nodes[failure], edge.byte);
            }
            if (next >= 0 && next != child) {
                ac->nodes[child].fail = next;
            } else {
                ac->nodes[child].fail = 0;
            }
            int32_t fail_state = ac->nodes[child].fail;
            if (ac->nodes[fail_state].terminal >= 0) {
                ac->nodes[child].output_link = fail_state;
            } else {
                ac->nodes[child].output_link = ac->nodes[fail_state].output_link;
            }
            queue.push_back(child);
        }
    }
    return ac;
}

void gsb_ac_free(GsbAc *ac) {
    delete ac;
}

const uint64_t *gsb_ac_counts(const GsbAc *ac) {
    return ac == nullptr ? nullptr : ac->counts.data();
}

void gsb_ac_scan(GsbAc *ac, const uint8_t *data, size_t length,
                 gsb_emit_fn emit, void *user_data) {
    if (ac == nullptr || data == nullptr) {
        return;
    }
    int32_t state = 0;
    for (size_t i = 0; i < length; ++i) {
        uint8_t byte = data[i];
        int32_t next = find_child(ac->nodes[state], byte);
        while (state != 0 && next < 0) {
            state = ac->nodes[state].fail;
            next = find_child(ac->nodes[state], byte);
        }
        if (next < 0) {
            state = 0;
        } else {
            state = next;
        }

        for (int32_t output = state; output >= 0; output = ac->nodes[output].output_link) {
            int32_t id = ac->nodes[output].terminal;
            if (id >= 0) {
                uint64_t end = static_cast<uint64_t>(i + 1);
                uint64_t start = end - ac->nodes[output].depth;
                ++ac->counts[id];
                if (emit != nullptr) {
                    emit(static_cast<uint32_t>(id), start, end, user_data);
                }
            }
        }
    }
}

}  // extern "C"
