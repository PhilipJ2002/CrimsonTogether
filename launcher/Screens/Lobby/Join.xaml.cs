// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Windows;
using System.Windows.Controls;

namespace Cdmp.Launcher.Screens;

internal sealed partial class Join : UserControl
{
    private readonly Shell _shell;
    private bool _open, _writing, _noCode;
    private (string? Code, string? Address) _pasted;  // the field shows only the code
    private News _says = null!;

    public Join(Shell shell)
    {
        DataContext = _shell = shell;
        InitializeComponent();
        DataObject.AddPastingHandler(Code, OnPasting);
        shell.PropertyChanged += (_, _) => Update();
        Update();
    }

    /// <summary>What Model.Join gets: the code in the field, with the address it came with.</summary>
    private string Typed => RoomCode.Find(Code.Text) is { } code && code == _pasted.Code ? $"{Code.Text} {_pasted.Address}" : Code.Text;

    private bool IsLooking => _shell.LobbyState != LobbyState.Off;

    private void Update()
    {
        var s = _shell;
        if (s.Screen != Screen.Join)
        {
            _open = false;
            return;
        }
        if (!_open)
        {
            (_open, _noCode) = (true, false);
            // What the friend sent is most likely what was copied last; else the code of last time.
            if (!IsLooking && ClipText.Read() is var text && RoomCode.Find(text) is { } copied && copied != s.Settings.HostCode) Take(text, copied);
            else if (Code.Text == "") Write(s.Settings.JoinCode ?? "");
        }
        // "Join Mika again" on the start screen never asked for a code.
        if (IsLooking && RoomCode.Find(Code.Text) != s.Settings.JoinCode) Write(s.Settings.JoinCode!);

        var (good, hint) = s.Model.CodeHint(Typed);
        bool hadFocus = IsKeyboardFocusWithin, empty = Code.Text == "" && !IsLooking;
        _says = IsLooking ? s.Looking
            : _noCode ? new(NoteKind.Bad, L.T("There is no invite in what you copied."), L.T("Paste"), Paste)
            : new(good switch { true => NoteKind.Good, false => NoteKind.Bad, _ => NoteKind.None }, hint, L.T("Paste"), Paste);
        (Says.Kind, Says.Text, Right.Content) = (_says.Kind, _says.Text, _says.Button);
        Says.SetResourceReference(ForegroundProperty, _says.Kind switch { NoteKind.Bad => "Warm", NoteKind.None => empty ? "Soft" : "Ivory", _ => "PaleGold" });
        (FirstPaste.Visibility, Right.Visibility) = empty ? (Visibility.Visible, Visibility.Collapsed) : (Visibility.Collapsed, Visibility.Visible);
        MyLine.Good = good == true;
        Enter.IsEnabled = good == true && !IsLooking;
        Code.IsReadOnly = IsLooking;
        // A name belongs to the code it came with.
        Friend.Text = s.Settings.FriendName != "" && RoomCode.Find(Code.Text) is { } code && code == s.Settings.JoinCode ? s.Settings.FriendName : L.T("Your friend");

        // Who waits for a host with an old launcher waits forever: the way out is here.
        bool nobody = IsLooking && s.LobbyState == LobbyState.Waiting && s.Nobody;
        Below.Text = nobody ? L.T("You are in as soon as the lobby opens.") : L.T("Next time you and this friend play, you need no invite.");
        Canvas.SetTop(Below, nobody ? 504 : 516);  // alone it stands in the middle of the ink
        OldLauncher.Visibility = nobody ? Visibility.Visible : Visibility.Collapsed;
        OldWords.Text = L.F("{0} is in the game already?", s.FriendStart);
        if (hadFocus && !IsKeyboardFocusWithin) (IsLooking ? Right : (UIElement)Code).Focus();
    }

    /// <summary>A code into the field, whole or as far as it goes, with its lines.</summary>
    private void Write(string signs, int? caret = null)
    {
        _writing = true;
        Code.Text = RoomCode.Format(signs);
        Code.CaretIndex = caret ?? Code.Text.Length;
        _writing = false;
    }

    private void OnTyped(object sender, TextChangedEventArgs e)
    {
        if (_writing) return;
        int before = RoomCode.Signs(Code.Text[..Code.CaretIndex]).Length;
        Write(RoomCode.Signs(Code.Text), before + Math.Max(0, before - 1) / 4);
        _noCode = false;
        Update();
    }

    /// <summary>Ctrl+V: a whole invite too, whatever was in the field. Something short may be a part of the code.</summary>
    private void OnPasting(object sender, DataObjectPastingEventArgs e)
    {
        var text = e.DataObject.GetData(DataFormats.UnicodeText) as string ?? "";
        if (RoomCode.Find(text) == null && text.Trim().Length <= 19) return;
        e.CancelCommand();
        Take(text);
    }

    private void Paste() => Take(ClipText.Read());

    private void Take(string text)
    {
        if (IsLooking) return;
        _noCode = RoomCode.Find(text) == null;
        if (!_noCode) Take(text, RoomCode.Find(text)!);
        Update();
    }

    private void Take(string invite, string code)
    {
        _pasted = (code, Line.Find(invite));
        Write(code);
    }

    private void OnButton(object sender, RoutedEventArgs e) => _says.Press!();
    private void OnJoin(object sender, RoutedEventArgs e) => _shell.JoinLobby(Typed);
    private void OnBack(object sender, RoutedEventArgs e) => _shell.Leave();
    private void OnAlone(object sender, RoutedEventArgs e) => _ = _shell.StartAloneAsync();
}
