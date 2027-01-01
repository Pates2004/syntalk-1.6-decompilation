using System.Runtime.InteropServices;
using System.Text;

namespace Syntalk.Sapi5Engine;

internal static class PolishPronunciation
{
    private const int MaxPhoneIds = 1024;
    private const char Tie = '\u0361';
    private const char Nasal = '\u0303';
    private const char Palatalized = '\u02b2';
    internal const char Silence = '\u0004';
    private static readonly string[] Vowels =
        ["a", "ɛ", "i", "ɔ", "u", "ɨ", "o\u0303", "e\u0303", "a", "ɛ", "i", "ɔ", "u", "", "o\u0303", "e\u0303"];
    private static readonly string[] Consonants =
        ["b", "bʲ", "d", "dʲ", "ɡ", "ɡʲ", "v", "vʲ", "z", "ʑ", "ʐ", "d͡z", "d͡ʑ", "d͡ʐ",
         "p", "pʲ", "t", "tʲ", "k", "kʲ", "f", "fʲ", "s", "ɕ", "ʂ", "t͡s", "t͡ɕ", "t͡ʂ",
         "m", "mʲ", "n", "ɲ", "ŋ", "n", "m", "n", "x", "xʲ", "x", "xʲ", "l", "lʲ",
         "w", "w", "w", "r", "rʲ", "j", "j"];

    internal static ReadOnlySpan<char> UnitPhones(uint id)
    {
        if (id == 0) return "\u0004";
        if (id is >= 1 and <= 48) return Vowels[(int)((id - 1) % 16)];
        if (id is >= 49 and <= 97) return Consonants[(int)(id - 49)];
        return "";
    }

    // The Windows Universal Phone Set supplies Unicode phone IDs for Polish.
    internal static string? Read(IntPtr phoneIds, ushort language)
    {
        if (phoneIds == IntPtr.Zero || language is not (0 or 0x0415)) return null;
        var phones = new List<char>();
        for (var index = 0; index < MaxPhoneIds; index++)
        {
            var phone = unchecked((char)Marshal.ReadInt16(phoneIds, index * sizeof(char)));
            if (phone == '\0') return ToSynTalk(phones);
            phones.Add(phone);
        }
        return null;
    }

    private static string? ToSynTalk(List<char> phones)
    {
        var result = new StringBuilder();
        for (var index = 0; index < phones.Count; index++)
        {
            var phone = phones[index];
            var next = index + 1 < phones.Count ? phones[index + 1] : '\0';
            if (phone is '.' or ' ' or '\u02c8' or '\u02cc') continue;

            string? unit;
            if (next == Tie && index + 2 < phones.Count)
            {
                unit = (phone, phones[index + 2]) switch
                {
                    ('t', 's') => "c", ('t', 'ʂ' or 'ʃ') => "cz", ('t', 'ɕ') => "ci",
                    ('d', 'z') => "dz", ('d', 'ʐ' or 'ʒ') => "drz", ('d', 'ʑ') => "dzi",
                    _ => null,
                };
                index += 2;
            }
            else if (next == Nasal && phone is 'a' or 'e' or 'ɛ' or 'o' or 'ɔ')
            {
                unit = phone is 'e' or 'ɛ' ? "en" : "an";
                index++;
            }
            else if (next == Palatalized)
            {
                unit = phone switch
                {
                    'b' => "bi", 'd' => "di", 'g' or 'ɡ' => "gi", 'v' => "wi",
                    'p' => "pi", 't' => "ti", 'k' => "ki", 'f' => "fi",
                    'm' => "mi", 'h' or 'x' => "chi", 'l' => "li", 'r' or 'ɾ' => "ri",
                    _ => null,
                };
                index++;
            }
            else
            {
                unit = phone switch
                {
                    'a' => "a", 'e' or 'ɛ' => "e", 'i' => "i", 'o' or 'ɔ' => "o", 'u' => "u", 'ɨ' or 'y' => "y",
                    'b' => "b", 'd' => "d", 'f' => "f", 'g' or 'ɡ' => "g", 'h' or 'x' => "h",
                    'j' => "jj", 'k' => "k", 'l' => "l", 'm' => "m", 'n' => "n", 'ŋ' => "ng", 'ɲ' => "ni",
                    'p' => "p", 'r' or 'ɾ' => "r", 's' => "s", 't' => "t", 'v' => "w", 'w' or 'ɫ' => "ll",
                    'z' => "z", 'ʂ' or 'ʃ' => "sz", 'ʐ' or 'ʒ' => "rz", 'ɕ' => "si", 'ʑ' => "zi",
                    _ => null,
                };
            }
            if (unit is null) return null;
            if (result.Length > 0) result.Append('-');
            result.Append(unit);
        }
        return result.Length is > 0 and <= 4088 ? $"\\Alf=({result})\\" : null;
    }
}
