// DnbPatternJson.hpp - JSON form of edited styles, used by saved patches and by
// the editor's .dnbstyle files.
//
// {
//   "format": "agmm-dnb-style", "version": 1,
//   "name": "Jungle", "bpm": 165, "chopBias": 1.0,
//   "lanes": {
//     "amen": {"groove": "9999999999999999", "fill": "9999999999999999", "level": [1.0, 1.0]},
//     "kick": {"groove": "9.........6.....", "fill": "9.....5...6....."}
//   }
// }
// Voices that are not listed are silent.
#pragma once
#include <jansson.h>
#include "DnbPattern.hpp"

namespace dnb
{

    // Stored in files: never rename these, only append.
    inline const char *laneKey(int i)
    {
        static const char *k[LANES] = {"amen", "think", "apache", "kick", "snare", "ghost", "hat", "rim",
                                       "dub", "conga", "bongo", "shaker", "metal", "glitch", "revcym"};
        return k[i];
    }

    constexpr const char *STYLE_FORMAT = "agmm-dnb-style";

    inline json_t *patternToJson(const Pattern &p, int index)
    {
        json_t *root = json_object();
        json_object_set_new(root, "format", json_string(STYLE_FORMAT));
        json_object_set_new(root, "version", json_integer(1));
        json_object_set_new(root, "name", json_string(styleName(index)));
        json_object_set_new(root, "bpm", json_integer(p.bpm));
        json_object_set_new(root, "chopBias", json_real(p.chopBias));
        json_t *lanes = json_object();
        for (int l = 0; l < LANES; l++)
        {
            if (!p.laneUsed(l))
                continue;
            json_t *lane = json_object();
            char text[STEPS + 1];
            p.writeLine(0, l, text);
            json_object_set_new(lane, "groove", json_string(text));
            p.writeLine(1, l, text);
            json_object_set_new(lane, "fill", json_string(text));
            if (Pattern::isBreak(l))
            {
                json_t *level = json_array();
                for (int b = 0; b < BARS; b++)
                    json_array_append_new(level, json_real(p.breakGain[b][l]));
                json_object_set_new(lane, "level", level);
            }
            json_object_set_new(lanes, laneKey(l), lane);
        }
        json_object_set_new(root, "lanes", lanes);
        return root;
    }

    // Returns false, leaving 'out' untouched, when the object is not a style.
    // Values out of range are clamped.
    inline bool patternFromJson(const json_t *root, Pattern &out)
    {
        if (!json_is_object(root))
            return false;
        const char *format = json_string_value(json_object_get(root, "format"));
        const json_t *lanes = json_object_get(root, "lanes");
        if (!format || std::strcmp(format, STYLE_FORMAT) != 0 || !json_is_object(lanes))
            return false;

        Pattern p;
        const json_t *j = json_object_get(root, "bpm");
        if (json_is_number(j))
        {
            const double v = json_number_value(j);
            p.bpm = v > BPM_MIN ? (v < BPM_MAX ? (int)std::floor(v + 0.5) : BPM_MAX) : BPM_MIN;
        }
        j = json_object_get(root, "chopBias");
        if (json_is_number(j))
        {
            const double v = json_number_value(j);
            p.chopBias = v > CHOP_MIN ? (v < CHOP_MAX ? (float)v : CHOP_MAX) : CHOP_MIN;
        }
        for (int l = 0; l < LANES; l++)
        {
            const json_t *lane = json_object_get(lanes, laneKey(l));
            if (!json_is_object(lane))
                continue;
            const char *groove = json_string_value(json_object_get(lane, "groove"));
            const char *fill = json_string_value(json_object_get(lane, "fill"));
            p.readLine(0, l, groove);
            p.readLine(1, l, fill ? fill : groove);
            if (Pattern::isBreak(l))
            {
                const json_t *level = json_object_get(lane, "level");
                for (int b = 0; b < BARS; b++)
                {
                    const json_t *v = json_array_get(level, b);
                    const double g = json_is_number(v) ? json_number_value(v) : 1.0;
                    p.breakGain[b][l] = g > 0.0 ? (g < 1.0 ? (float)g : 1.f) : 0.f;
                }
            }
        }
        out = p;
        return true;
    }

    // The edited styles of a patch: an array of styles, each with its number.
    inline json_t *bankToJson(const StyleBank &bank)
    {
        json_t *list = json_array();
        const StyleBank::Map edits = bank.edits();
        for (StyleBank::Map::const_iterator it = edits.begin(); it != edits.end(); ++it)
        {
            json_t *entry = patternToJson(it->second, it->first);
            json_object_set_new(entry, "style", json_integer(it->first));
            json_array_append_new(list, entry);
        }
        return list;
    }

    // Replaces the bank's contents; a missing list empties it.
    inline void bankFromJson(const json_t *list, StyleBank &bank)
    {
        StyleBank::Map edits;
        for (size_t i = 0; i < json_array_size(list); i++)
        {
            const json_t *entry = json_array_get(list, i);
            const json_t *number = json_object_get(entry, "style");
            if (!json_is_integer(number))
                continue;
            const json_int_t index = json_integer_value(number);
            Pattern p;
            if (index >= 0 && index < styleCount() && patternFromJson(entry, p) &&
                p != factoryPattern((int)index))
                edits[(int)index] = p;
        }
        bank.replaceAll(edits);
    }

} // namespace dnb
