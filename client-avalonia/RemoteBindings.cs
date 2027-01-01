using System;
using System.Collections.Generic;
using System.IO;
using System.Text.Json;
using Avalonia.Input;
using static PS5Suite.ChiakiNative;

namespace PS5Suite;

// Positive values are Avalonia keys. Negative values are mouse buttons.
internal sealed class RemoteBindings
{
    public const int LeftMouse = -1, RightMouse = -2, MiddleMouse = -3;
    public record ActionRow(string Id, string Name, uint Button, Key Primary, int Alternate = 0);
    public static readonly ActionRow[] Rows =
    [
        new("moveUp", "Move forward", 0, Key.W),
        new("moveLeft", "Move left", 0, Key.A),
        new("moveDown", "Move back", 0, Key.S),
        new("moveRight", "Move right", 0, Key.D),
        new("lookUp", "Look up", 0, Key.I),
        new("lookLeft", "Look left", 0, Key.J),
        new("lookDown", "Look down", 0, Key.K),
        new("lookRight", "Look right", 0, Key.L),
        new("up", "D-pad up", BTN_DPAD_UP, Key.Up),
        new("left", "D-pad left", BTN_DPAD_LEFT, Key.Left),
        new("down", "D-pad down", BTN_DPAD_DOWN, Key.Down),
        new("right", "D-pad right", BTN_DPAD_RIGHT, Key.Right),
        new("l3", "L3 · Left stick", BTN_L3, Key.F1, (int)Key.LeftShift),
        new("r3", "R3 · Right stick", BTN_R3, Key.F2, MiddleMouse),
        new("cross", "✕   Cross", BTN_CROSS, Key.Enter, (int)Key.Space),
        new("circle", "○   Circle", BTN_MOON, Key.Escape, (int)Key.Back),
        new("square", "□   Square", BTN_BOX, Key.F),
        new("triangle", "△   Triangle", BTN_PYRAMID, Key.T),
        new("l1", "L1 · Bumper", BTN_L1, Key.PageUp),
        new("r1", "R1 · Bumper", BTN_R1, Key.PageDown),
        new("l2", "L2 · Trigger", BTN_L2, Key.Q, RightMouse),
        new("r2", "R2 · Trigger", BTN_R2, Key.E, LeftMouse),
        new("options", "Options", BTN_OPTIONS, Key.O),
        new("create", "Create", BTN_SHARE, Key.N),
        new("ps", "PS button", BTN_PS, Key.P),
        new("touch", "Touchpad", BTN_TOUCHPAD, Key.Tab),
        new("touchLeft", "Touchpad left", BTN_PAD_LEFT, Key.G),
        new("touchRight", "Touchpad right", BTN_PAD_RIGHT, Key.H)
    ];

    public Dictionary<string, int[]> Slots { get; set; } = new();
    public double Sensitivity { get; set; } = 1;
    public bool InvertY { get; set; }
    public static string FileName => Path.Combine(Environment.GetFolderPath(
        Environment.SpecialFolder.LocalApplicationData), "PS5Suite", "remote-controls.json");

    public RemoteBindings()
    {
        foreach (var r in Rows) Slots[r.Id] = [(int)r.Primary, r.Alternate];
    }

    public static RemoteBindings Load(string path)
    {
        try
        {
            if (!File.Exists(path)) return new();
            var saved = JsonSerializer.Deserialize<RemoteBindings>(File.ReadAllText(path));
            if (saved?.Slots == null) return new();
            var used = new HashSet<int>();
            foreach (var row in Rows)
            {
                if (!saved.Slots.TryGetValue(row.Id, out var slots) || slots?.Length != 2) return new();
                foreach (int key in slots)
                    if (key != 0 && (key < MiddleMouse || (key > 0 && !Enum.IsDefined((Key)key)) || !used.Add(key)))
                        return new();
            }
            saved.Sensitivity = Math.Clamp(saved.Sensitivity, 0.2, 4);
            return saved;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or JsonException) { return new(); }
    }

    public void Save(string path)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        var temp = path + "." + Guid.NewGuid().ToString("N") + ".tmp";
        try
        {
            File.WriteAllText(temp, JsonSerializer.Serialize(this, new JsonSerializerOptions { WriteIndented = true }));
            File.Move(temp, path, true);
        }
        finally { if (File.Exists(temp)) File.Delete(temp); }
    }

    public string? Assign(string id, int slot, int input)
    {
        int previous = Slots[id][slot];
        if (previous == input) return null;
        Slots[id][slot] = input;
        if (input == 0) return null;
        foreach (var row in Rows)
            for (int i = 0; i < 2; ++i)
                if ((row.Id != id || i != slot) && Slots[row.Id][i] == input)
                {
                    Slots[row.Id][i] = previous;
                    return row.Name;
                }
        return null;
    }

    public bool Uses(Key key)
    {
        if (key == Key.None) return false;
        foreach (var row in Rows)
        {
            var pair = Slots[row.Id];
            if (pair[0] == (int)key || pair[1] == (int)key) return true;
        }
        return false;
    }

    public PadState State(HashSet<Key> held, uint mouse, short rx, short ry)
    {
        bool Pressed(int input) => input > 0 ? held.Contains((Key)input)
            : input < 0 && (mouse & (1u << (-input - 1))) != 0;
        bool Active(string id) => Pressed(Slots[id][0]) || Pressed(Slots[id][1]);
        short Axis(string minus, string plus) =>
            (short)((Active(plus) ? 32767 : 0) - (Active(minus) ? 32767 : 0));
        uint buttons = 0;
        foreach (var row in Rows)
            if (row.Button != 0 && Active(row.Id)) buttons |= row.Button;
        var state = new PadState(buttons, Axis("moveLeft","moveRight"), Axis("moveUp","moveDown"),
            Axis("lookLeft","lookRight"), Axis("lookUp","lookDown"),
            (buttons & BTN_L2) != 0 ? (byte)255 : (byte)0,
            (buttons & BTN_R2) != 0 ? (byte)255 : (byte)0);
        return state.Or(new PadState(0,0,0,rx,ry,0,0));
    }
}

internal sealed class MouseLook
{
    private double _x, _y;
    public void Reset() => _x = _y = 0;
    public (short, short) Sample(double dx, double dy, double ms, RemoteBindings cfg)
    {
        // Average velocity over a short interval so uneven UI ticks don't change aim speed.
        ms = Math.Clamp(ms, 1, 60);
        double mix = 1 - Math.Exp(-ms / 14);
        _x += (dx / ms - _x) * mix;
        _y += (dy / ms - _y) * mix;
        double speed = Math.Sqrt(_x * _x + _y * _y);
        if (speed < 0.015) return (0,0);
        double scale = Math.Min(1, 0.15 + speed * cfg.Sensitivity) * 32767 / speed;
        return ((short)(_x * scale), (short)(_y * scale * (cfg.InvertY ? -1 : 1)));
    }
}
