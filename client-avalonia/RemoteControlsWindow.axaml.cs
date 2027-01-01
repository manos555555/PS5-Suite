using System;
using System.Collections.Generic;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Layout;

namespace PS5Suite;

public partial class RemoteControlsWindow : Window
{
    private RemoteBindings _edit = RemoteBindings.Load(RemoteBindings.FileName);
    private readonly Dictionary<(string Id, int Slot), Button> _buttons = new();
    private (string Id, int Slot)? _target;
    private const string DefaultHint = "Without a controller, click the video to aim with the mouse. Esc releases the pointer. Both bindings work for each action.";

    public RemoteControlsWindow()
    {
        InitializeComponent();
        AddHandler(KeyDownEvent, CaptureKey, RoutingStrategies.Tunnel, true);
        Speed.PropertyChanged += (_, e) =>
        {
            if (e.Property.Name == "Value") SpeedValue.Text = $"{Speed.Value:0.0}×";
        };
        foreach (var list in new[] { MotionList, ButtonList })
        {
            Grid line = Row();
            var label = new TextBlock { Text = list == MotionList ? "Movement" : "Buttons" };
            label.Classes.Add("heading");
            line.Children.Add(label);
            for (int i = 1; i <= 2; i++)
            {
                var title = new TextBlock { Text = i == 1 ? "Primary" : "Alternate",
                    FontSize = 12, Opacity = .7, HorizontalAlignment = HorizontalAlignment.Center };
                Grid.SetColumn(title, i);
                line.Children.Add(title);
            }
            list.Children.Add(line);
        }
        foreach (var row in RemoteBindings.Rows)
        {
            var list = MotionList.Children.Count <= RemoteBindings.Rows.Length / 2 ? MotionList : ButtonList;
            var line = Row();
            line.Children.Add(new TextBlock { Text = row.Name, FontSize = 13, VerticalAlignment = VerticalAlignment.Center });
            for (int i = 0; i < 2; i++)
            {
                var target = (row.Id, i);
                var button = new Button();
                button.Classes.Add("binding");
                button.Click += (_, _) =>
                {
                    _target = target;
                    Listening.Text = $"Press a key for {row.Name}";
                    Refresh();
                };
                _buttons.Add(target, button);
                Grid.SetColumn(button, i+1);
                line.Children.Add(button);
            }
            list.Children.Add(line);
        }
        LoadOptions();
    }

    private static Grid Row() => new() { ColumnDefinitions = new ColumnDefinitions("*,0.8*,0.8*"), ColumnSpacing = 5 };
    private void LoadOptions()
    {
        Speed.Value = _edit.Sensitivity;
        SpeedValue.Text = $"{Speed.Value:0.0}×";
        Invert.IsChecked = _edit.InvertY;
        StopEditing(DefaultHint);
    }

    private static string Display(int input) => input switch
    {
        0 => "—", RemoteBindings.LeftMouse => "Left click",
        RemoteBindings.RightMouse => "Right click", RemoteBindings.MiddleMouse => "Middle click",
        (int)Key.LeftShift => "Left Shift", (int)Key.RightShift => "Right Shift",
        (int)Key.Escape => "Esc", (int)Key.Back => "Backspace", (int)Key.Enter => "Enter",
        (int)Key.PageUp => "Page Up", (int)Key.PageDown => "Page Down",
        _ => ((Key)input).ToString()
    };

    private void Refresh()
    {
        foreach (var (target, button) in _buttons)
        {
            bool editing = _target == target;
            button.Classes.Set("listening", editing);
            button.Content = editing ? "Press a key…" : Display(_edit.Slots[target.Id][target.Slot]);
        }
        Hint.IsVisible = !_target.HasValue;
        BindingTools.IsVisible = _target.HasValue;
    }

    private void CaptureKey(object? sender, KeyEventArgs e)
    {
        if (!_target.HasValue)
        {
            if (e.Key == Key.Escape) { e.Handled = true; Close(); }
            return;
        }
        if (e.Key == Key.None || e.KeyModifiers.HasFlag(KeyModifiers.Meta)) return;
        e.Handled = true;
        Assign((int)e.Key);
    }

    private void Assign(int input)
    {
        if (_target is not { } target) return;
        string? other = _edit.Assign(target.Id, target.Slot, input);
        StopEditing(other == null ? DefaultHint : $"{Display(input)} was already assigned. The binding for {other} was swapped.");
    }

    private void StopEditing(string message)
    {
        _target = null;
        Hint.Text = message;
        Refresh();
    }

    private void LeftClick(object? sender, RoutedEventArgs e) => Assign(RemoteBindings.LeftMouse);
    private void RightClick(object? sender, RoutedEventArgs e) => Assign(RemoteBindings.RightMouse);
    private void MiddleClick(object? sender, RoutedEventArgs e) => Assign(RemoteBindings.MiddleMouse);
    private void ClearClick(object? sender, RoutedEventArgs e) => Assign(0);
    private void StopClick(object? sender, RoutedEventArgs e) => StopEditing(DefaultHint);
    private void DefaultsClick(object? sender, RoutedEventArgs e) { _edit = new(); LoadOptions(); }
    private void CancelClick(object? sender, RoutedEventArgs e) => Close();

    private void SaveClick(object? sender, RoutedEventArgs e)
    {
        _edit.Sensitivity = Speed.Value;
        _edit.InvertY = Invert.IsChecked == true;
        try { _edit.Save(RemoteBindings.FileName); }
        catch (Exception ex) { StopEditing($"Could not save controls. {ex.Message}"); return; }
        Close();
    }
}
