/* Copyright (c) Zorro DJ, Northern Italy
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Original undisk encoder, GPL-2.0-or-later.
 * Format reference: public-domain xDMS u_heavy.cpp / maketbl.cpp.
 *
 * HEAVY stores explicit canonical Huffman lengths, not an adaptive tree.
 * We tokenize with bounded LZ hash chains, count symbol frequencies,
 * build two Huffman trees, then emit tables and tokens MSB-first.
 * No Amiga code, decoder globals or emulated registers are needed.
 */
#include "dms_heavy.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <queue>
#include <utility>
#include <vector>

namespace {
constexpr unsigned CharacterCount = 510;
constexpr unsigned MaximumMatch = 256;
constexpr unsigned NoPosition = ~0u;

class BitWriter {
public:
    std::vector<unsigned char> bytes;
    void put(unsigned value, unsigned count) {
        for (unsigned remaining = count; remaining; --remaining) {
            if (used_bits == 0) bytes.push_back(0);
            bytes.back() |= ((value >> (remaining - 1)) & 1u) << (7 - used_bits);
            used_bits = (used_bits + 1) & 7u;
        }
    }
private:
    unsigned used_bits = 0;
};

struct Token {
    unsigned symbol;             // literal 0..255, match length+253
    unsigned position_symbol;    // log2(distance-1)+1, or repeat marker
    unsigned position_extra;
};

struct HuffmanCodes {
    std::vector<unsigned> lengths;
    std::vector<unsigned> codes;
    unsigned single_symbol = 0;
    bool single = false;

    explicit HuffmanCodes(const std::vector<unsigned> &frequencies)
        : lengths(frequencies.size(), 0), codes(frequencies.size(), 0) {
        struct Node { unsigned weight; int left, right, symbol; };
        std::vector<Node> nodes;
        using Entry = std::pair<unsigned, unsigned>;
        std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> heap;
        std::vector<unsigned> active;
        for (unsigned symbol = 0; symbol < frequencies.size(); ++symbol) {
            if (!frequencies[symbol]) continue;
            active.push_back(symbol);
            nodes.push_back({frequencies[symbol], -1, -1, int(symbol)});
            heap.push({frequencies[symbol], unsigned(nodes.size() - 1)});
        }
        // A track containing only literals needs no position tokens.
        if (active.empty()) active.push_back(0);
        if (active.size() == 1) {
            single = true;
            single_symbol = active.front();
            return;
        }
        while (heap.size() > 1) {
            Entry left = heap.top(); heap.pop();
            Entry right = heap.top(); heap.pop();
            nodes.push_back({left.first + right.first, int(left.second),
                             int(right.second), -1});
            heap.push({nodes.back().weight, unsigned(nodes.size() - 1)});
        }
        std::vector<std::pair<unsigned, unsigned>> pending{{heap.top().second, 0}};
        unsigned maximum_depth = 0;
        while (!pending.empty()) {
            auto [index, depth] = pending.back(); pending.pop_back();
            const Node &node = nodes[index];
            if (node.symbol >= 0) {
                lengths[node.symbol] = depth;
                maximum_depth = std::max(maximum_depth, depth);
            } else {
                pending.push_back({unsigned(node.left), depth + 1});
                pending.push_back({unsigned(node.right), depth + 1});
            }
        }
        // The reference decoder has 16-bit codeword arithmetic. In the
        // unlikely event of an over-deep tree, use a complete balanced
        // tree instead of emitting unsupported lengths or clipping them.
        if (maximum_depth > 16) {
            std::sort(active.begin(), active.end(), [&](unsigned a, unsigned b) {
                return frequencies[a] != frequencies[b]
                    ? frequencies[a] > frequencies[b] : a < b;
            });
            unsigned shallow_depth = 0;
            while ((1u << (shallow_depth + 1)) <= active.size()) ++shallow_depth;
            unsigned shallow_count = (1u << (shallow_depth + 1)) - active.size();
            for (unsigned index = 0; index < active.size(); ++index)
                lengths[active[index]] = shallow_depth + (index >= shallow_count);
        }
        // Canonical ordering: increasing length, then increasing symbol.
        std::array<unsigned, 17> counts{}, next{};
        for (unsigned length : lengths) if (length) ++counts[length];
        unsigned code = 0;
        for (unsigned length = 1; length <= 16; ++length) {
            code = (code + counts[length - 1]) << 1;
            next[length] = code;
        }
        for (unsigned symbol = 0; symbol < lengths.size(); ++symbol)
            if (lengths[symbol]) codes[symbol] = next[lengths[symbol]]++;
    }

    void write_table(BitWriter &writer, unsigned count_bits, unsigned length_bits) const {
        if (single) {
            writer.put(0, count_bits);
            writer.put(single_symbol, count_bits);
            return;
        }
        unsigned count = lengths.size();
        while (count && lengths[count - 1] == 0) --count;
        writer.put(count, count_bits);
        for (unsigned symbol = 0; symbol < count; ++symbol)
            writer.put(lengths[symbol], length_bits);
    }

    void emit(BitWriter &writer, unsigned symbol) const {
        writer.put(codes[symbol], lengths[symbol]);
    }
};

std::vector<Token> tokenize(const unsigned char *input, unsigned size,
                            unsigned window, unsigned position_count) {
    std::array<unsigned, 65536> head;
    head.fill(NoPosition);
    std::vector<unsigned> previous(size, NoPosition);
    std::vector<Token> tokens;
    unsigned last_distance_value = 0;
    // Older xDMS does not reset lastlen in Init_Decrunchers(), while
    // the UAE fork does. Establish it explicitly before using repeat.
    bool have_last_distance = false;
    for (unsigned position = 0; position < size;) {
        unsigned match_length = 0, match_distance = 0;
        if (position + 2 < size) {
            unsigned key = (input[position] << 8) | input[position + 1];
            unsigned candidate = head[key];
            unsigned searched = 0;
            while (candidate != NoPosition && searched++ < 128) {
                unsigned distance = position - candidate;
                if (distance > window) break;
                unsigned length = 0;
                // Input comparison naturally handles overlapping copies:
                // candidate+length may point into the current match.
                while (length < MaximumMatch && position + length < size &&
                       input[candidate + length] == input[position + length])
                    ++length;
                if (length > match_length) {
                    match_length = length;
                    match_distance = distance;
                }
                if (match_length == MaximumMatch) break;
                candidate = previous[candidate];
            }
        }
        unsigned consumed = 1;
        if (match_length >= 3) {
            unsigned distance_value = match_distance - 1;
            unsigned position_symbol = 0;
            unsigned position_extra = 0;
            if (have_last_distance && distance_value == last_distance_value) {
                position_symbol = position_count - 1;
            } else {
                for (unsigned value = distance_value; value; value >>= 1)
                    ++position_symbol;
                if (position_symbol)
                    position_extra = distance_value - (1u << (position_symbol - 1));
                last_distance_value = distance_value;
                have_last_distance = true;
            }
            tokens.push_back({match_length + 253, position_symbol, position_extra});
            consumed = match_length;
        } else {
            tokens.push_back({input[position], 0, 0});
        }
        for (unsigned index = position; index < position + consumed; ++index) {
            if (index + 1 >= size) break;
            unsigned key = (input[index] << 8) | input[index + 1];
            previous[index] = head[key];
            head[key] = index;
        }
        position += consumed;
    }
    return tokens;
}

std::vector<unsigned char> encode(const unsigned char *input, unsigned size, int mode) {
    unsigned window = mode == 5 ? 4096 : 8192;
    unsigned position_count = mode == 5 ? 14 : 15;
    std::vector<Token> tokens = tokenize(input, size, window, position_count);
    std::vector<unsigned> character_frequency(CharacterCount, 0);
    std::vector<unsigned> position_frequency(position_count, 0);
    for (const Token &token : tokens) {
        ++character_frequency[token.symbol];
        if (token.symbol >= 256) ++position_frequency[token.position_symbol];
    }
    HuffmanCodes characters(character_frequency), positions(position_frequency);
    BitWriter writer;
    characters.write_table(writer, 9, 5);
    positions.write_table(writer, 5, 4);
    for (const Token &token : tokens) {
        characters.emit(writer, token.symbol);
        if (token.symbol < 256) continue;
        positions.emit(writer, token.position_symbol);
        if (token.position_symbol && token.position_symbol != position_count - 1)
            writer.put(token.position_extra, token.position_symbol - 1);
    }
    return writer.bytes;
}
} // namespace

int dms_heavy_pack_track(const unsigned char *original, unsigned original_length,
                         const unsigned char *rle, unsigned rle_length,
                         int mode, dms_heavy_result *result) {
    if (!original || !rle || !result || (mode != 5 && mode != 6) ||
        !original_length || original_length > 11264 || !rle_length || rle_length > 22528)
        return -1;
    std::vector<unsigned char> raw_candidate = encode(original, original_length, mode);
    std::vector<unsigned char> rle_candidate = encode(rle, rle_length, mode);
    bool use_rle = rle_candidate.size() < raw_candidate.size();
    const auto &selected = use_rle ? rle_candidate : raw_candidate;
    if (selected.size() > sizeof result->output) return -1;
    std::memcpy(result->output, selected.data(), selected.size());
    result->output_length = selected.size();
    result->intermediate_length = use_rle ? rle_length : original_length;
    result->flags = 2 | (use_rle ? 4 : 0); // explicit trees, optional RLE
    return 0;
}
