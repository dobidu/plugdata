/*
 // Copyright (c) 2026 Carlos Eduardo Batista (Bidu)
 // pd-repente — see LICENSE.txt
*/

#include "PatchValidator.h"
#include <unordered_set>
#include <vector>

namespace RepentePd {

namespace {

// Box indices are local to their enclosing canvas, so nested "#N canvas ...
// #X restore ...;" subpatches need their own counter — connects inside a
// subpatch can't reference boxes at the parent level or vice versa.
struct Frame {
    int nextIndex = 0;
    std::unordered_set<int> arrayIndices;
};

} // anonymous namespace

juce::String PatchValidator::sanitizeConnections(juce::String const& patchText, int& outRemoved)
{
    outRemoved = 0;

    std::vector<Frame> stack;
    juce::StringArray output;

    for (auto const& rawLine : juce::StringArray::fromLines(patchText)) {
        auto const tokens = juce::StringArray::fromTokens(rawLine.trim().trimCharactersAtEnd(";"), " ", "");

        if (tokens.size() >= 2 && tokens[0] == "#N" && tokens[1] == "canvas") {
            stack.push_back({});
            output.add(rawLine);
            continue;
        }

        if (stack.empty()) {
            // Text before the first "#N canvas" header — not our concern here.
            output.add(rawLine);
            continue;
        }

        if (tokens.size() >= 2 && tokens[0] == "#X" && tokens[1] == "restore") {
            stack.pop_back();
            if (!stack.empty())
                stack.back().nextIndex++; // the subpatch itself becomes one box in the parent
            output.add(rawLine);
            continue;
        }

        if (tokens.size() >= 6 && tokens[0] == "#X" && tokens[1] == "connect") {
            int const srcIdx = tokens[2].getIntValue();
            int const dstIdx = tokens[4].getIntValue();
            auto const& frame = stack.back();
            if (frame.arrayIndices.count(srcIdx) || frame.arrayIndices.count(dstIdx)) {
                ++outRemoved;
                continue; // drop: references a non-connectable box
            }
            output.add(rawLine);
            continue;
        }

        if (tokens.size() >= 2 && tokens[0] == "#X"
            && (tokens[1] == "obj" || tokens[1] == "msg" || tokens[1] == "text"
                || tokens[1] == "floatatom" || tokens[1] == "symbolatom"
                || tokens[1] == "listbox" || tokens[1] == "array"
                || tokens[1] == "scalar")) {
            auto& frame = stack.back();
            if (tokens[1] == "array")
                frame.arrayIndices.insert(frame.nextIndex);
            frame.nextIndex++;
        }

        output.add(rawLine);
    }

    return output.joinIntoString("\n");
}

} // namespace RepentePd
