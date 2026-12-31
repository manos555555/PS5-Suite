// The payload answers in English. What we know it can say about Remote Play and
// the extra controllers is shown here in the app's language; numbers and codes
// after the sentence stay as they came. Anything else is shown as it is.

using System;

namespace PS5Suite
{
    internal static class ConsoleText
    {
        private static readonly string[] Known =
        {
            "the console gave no PIN",
            "this firmware does not offer Remote Play pairing here",
            "no signed-in user with a PSN account",
            "the device sent a different PIN",
            "the console does not accept this account id",
            "the console gave up on the device",
            "the console said no to the device",
            "no device used the PIN in time",
            "the registry is not available on this firmware",
            "the per-user permission needs firmware 10.00 or later",
            "the registry refused the change",
            "a Remote Play call is still running — try again in a few seconds",
            "Remote Play did not answer",
            "All extra controllers are taken",
            "The console refused the controller",
            "the console's payload is too old",
        };

        public static string Show(string? text)
        {
            if (string.IsNullOrEmpty(text)) return "";
            const string notPaired = "not paired: ";
            if (text.StartsWith(notPaired, StringComparison.Ordinal))
                return Loc.T("not paired") + ": " + Show(text[notPaired.Length..]);

            foreach (var k in Known)
                if (text.StartsWith(k, StringComparison.Ordinal) &&
                    (text.Length == k.Length || text[k.Length] is ' ' or ':'))
                    return Loc.T(k) + text[k.Length..];
            return text;
        }
    }
}
