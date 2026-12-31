using System;
using System.Collections.Generic;
using System.Reflection;
using System.Text.Json;
using Avalonia;
using Avalonia.Markup.Xaml;

namespace PS5Suite
{
    // Translations. The English text in the source is the key; a language file
    // (Assets/i18n/<code>.json, built into the app) maps it to the translation.
    // Whatever a file does not have stays English.
    //
    //   XAML:  Text="{local:T 'Send payload'}"      follows a language change live
    //   C#:    Loc.T("Copied {0} files", count)      is read when it is shown
    public static class Loc
    {
        public sealed record Language(string Code, string Name)
        {
            public override string ToString() => Name;
        }

        public static IReadOnlyList<Language> Languages { get; } = new Language[]
        {
            new("en", "English"),
            new("el", "Ελληνικά"),
            new("es", "Español"),
            new("pt-BR", "Português (Brasil)"),
            new("fr", "Français"),
            new("de", "Deutsch"),
            new("it", "Italiano"),
            new("ru", "Русский"),
            new("zh-Hans", "简体中文"),
            new("ja", "日本語"),
        };

        public static string Current { get; private set; } = "en";
        public static event Action? Changed;

        private static Dictionary<string, string> _texts = new();
        private static readonly Dictionary<string, string> _before = new(); // translation -> English
        // Weak, so a closed dialog is not kept alive by its own labels.
        private static readonly List<(string Key, WeakReference<IObserver<object?>> Observer)> _live = new();

        /// <summary>Switches language. Empty or unknown means English, the default.</summary>
        public static void Use(string? code)
        {
            var next = Known(code) ? code! : "en";
            if (next == Current) return;
            _before.Clear();
            foreach (var pair in _texts) _before.TryAdd(pair.Value, pair.Key);
            Current = next;
            _texts = Load(next);
            for (int i = _live.Count - 1; i >= 0; i--)
            {
                if (_live[i].Observer.TryGetTarget(out var observer)) observer.OnNext(T(_live[i].Key));
                else _live.RemoveAt(i);
            }
            Changed?.Invoke();
        }

        /// <summary>A text that code wrote in the previous language, in the current one; null if it is not one.</summary>
        public static string? Again(string shown)
        {
            int start = 0;
            while (start < shown.Length && !char.IsLetterOrDigit(shown[start])) start++;
            string english;
            if (_before.TryGetValue(shown, out var exact)) english = exact;
            else if (start > 0 && _before.TryGetValue(shown[start..], out var rest)) english = shown[..start] + rest;
            else english = shown;           // it may have been English
            var now = T(english);
            return now == shown ? null : now;
        }

        public static string T(string english)
        {
            if (_texts.Count == 0) return english;
            if (_texts.TryGetValue(english, out var exact)) return exact;

            // "📤 Upload" is translated through "Upload": the icon stays as it is.
            int start = 0;
            while (start < english.Length && !char.IsLetterOrDigit(english[start])) start++;
            if (start > 0 && start < english.Length && _texts.TryGetValue(english[start..], out var rest))
                return english[..start] + rest;
            return english;
        }

        public static string T(string english, params object?[] args)
        {
            try { return string.Format(T(english), args); }
            catch (FormatException) { return string.Format(english, args); } // a broken translation
        }

        public static IObservable<object?> Watch(string english) => new Watched(english);

        private static bool Known(string? code)
        {
            foreach (var language in Languages)
                if (language.Code == code) return true;
            return false;
        }

        private static Dictionary<string, string> Load(string code)
        {
            if (code == "en") return new();
            try
            {
                using var stream = Assembly.GetExecutingAssembly().GetManifestResourceStream($"i18n.{code}.json");
                if (stream == null) return new();
                return JsonSerializer.Deserialize<Dictionary<string, string>>(stream) ?? new();
            }
            catch (Exception ex)
            {
                App.LogToFile($"Language {code} could not be read: {ex.Message}");
                return new();
            }
        }

        private sealed class Watched : IObservable<object?>
        {
            private readonly string _key;
            public Watched(string key) => _key = key;

            public IDisposable Subscribe(IObserver<object?> observer)
            {
                var entry = (_key, new WeakReference<IObserver<object?>>(observer));
                _live.Add(entry);
                observer.OnNext(T(_key));
                return new Unsubscribe(entry);
            }

            private sealed class Unsubscribe : IDisposable
            {
                private readonly (string, WeakReference<IObserver<object?>>) _entry;
                public Unsubscribe((string, WeakReference<IObserver<object?>>) entry) => _entry = entry;
                public void Dispose() => _live.Remove(_entry);
            }
        }
    }

    public sealed class TExtension : MarkupExtension
    {
        public TExtension(string key) => Key = key;
        public string Key { get; }
        public override object ProvideValue(IServiceProvider serviceProvider) => Loc.Watch(Key).ToBinding();
    }
}
