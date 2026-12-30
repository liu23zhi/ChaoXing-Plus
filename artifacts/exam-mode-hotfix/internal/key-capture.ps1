param(
    [Parameter(Mandatory = $true)][string]$LogPath,
    [Parameter(Mandatory = $true)][string]$StopFile,
    [Parameter(Mandatory = $true)][int]$ParentPid
)

# Deliberate, visible diagnostic capture for the disposable test sandbox only.
# It records key transitions and the foreground window while the launcher runs.
$source = @'
using System;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;

public static class SandboxKeyTrace
{
    [DllImport("user32.dll")] private static extern short GetAsyncKeyState(int vKey);
    [DllImport("user32.dll")] private static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] private static extern int GetWindowText(IntPtr hWnd, StringBuilder text, int maxCount);
    [DllImport("user32.dll")] private static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint processId);

    private static string Clean(string value)
    {
        if (String.IsNullOrEmpty(value)) return "";
        return value.Replace('\t', ' ').Replace('\r', ' ').Replace('\n', ' ');
    }

    private static string KeyName(int vk)
    {
        if (vk >= 0x41 && vk <= 0x5A) return ((char)vk).ToString();
        if (vk >= 0x30 && vk <= 0x39) return ((char)vk).ToString();
        if (vk >= 0x70 && vk <= 0x87) return "F" + (vk - 0x6F);
        if (vk >= 0x60 && vk <= 0x69) return "Num" + (vk - 0x60);
        switch (vk)
        {
            case 0x08: return "Backspace";
            case 0x09: return "Tab";
            case 0x0D: return "Enter";
            case 0x10: return "Shift";
            case 0x11: return "Ctrl";
            case 0x12: return "Alt";
            case 0x13: return "Pause";
            case 0x14: return "CapsLock";
            case 0x1B: return "Escape";
            case 0x20: return "Space";
            case 0x21: return "PageUp";
            case 0x22: return "PageDown";
            case 0x23: return "End";
            case 0x24: return "Home";
            case 0x25: return "Left";
            case 0x26: return "Up";
            case 0x27: return "Right";
            case 0x28: return "Down";
            case 0x2C: return "PrintScreen";
            case 0x2D: return "Insert";
            case 0x2E: return "Delete";
            case 0x5B: return "LWin";
            case 0x5C: return "RWin";
            case 0x5D: return "Apps";
            case 0x90: return "NumLock";
            case 0x91: return "ScrollLock";
            case 0xA0: return "LShift";
            case 0xA1: return "RShift";
            case 0xA2: return "LCtrl";
            case 0xA3: return "RCtrl";
            case 0xA4: return "LAlt";
            case 0xA5: return "RAlt";
            case 0xBA: return "Semicolon";
            case 0xBB: return "Equal";
            case 0xBC: return "Comma";
            case 0xBD: return "Minus";
            case 0xBE: return "Period";
            case 0xBF: return "Slash";
            case 0xC0: return "Backquote";
            case 0xDB: return "LeftBracket";
            case 0xDC: return "Backslash";
            case 0xDD: return "RightBracket";
            case 0xDE: return "Quote";
            default: return "VK_0x" + vk.ToString("X2");
        }
    }

    public static void Run(string logPath, string stopPath, int parentPid)
    {
        bool[] wasDown = new bool[256];
        UTF8Encoding encoding = new UTF8Encoding(false);
        using (StreamWriter writer = new StreamWriter(logPath, false, encoding))
        {
            writer.AutoFlush = true;
            writer.WriteLine("timestamp\tevent\tvk\tkey\tforeground_pid\tforeground_process\tforeground_title");
            while (!File.Exists(stopPath))
            {
                try { Process.GetProcessById(parentPid); }
                catch { break; }
                IntPtr foreground = GetForegroundWindow();
                uint processId = 0;
                GetWindowThreadProcessId(foreground, out processId);
                StringBuilder title = new StringBuilder(512);
                GetWindowText(foreground, title, title.Capacity);
                string processName = "";
                try { if (processId != 0) processName = Process.GetProcessById((int)processId).ProcessName; }
                catch { }
                string windowTitle = Clean(title.ToString());
                for (int vk = 1; vk < 255; vk++)
                {
                    bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
                    if (down == wasDown[vk]) continue;
                    wasDown[vk] = down;
                    string line = String.Format(System.Globalization.CultureInfo.InvariantCulture,
                        "{0:yyyy-MM-ddTHH:mm:ss.fffK}\t{1}\t0x{2:X2}\t{3}\t{4}\t{5}\t{6}",
                        DateTime.Now, down ? "down" : "up", vk, KeyName(vk), processId, Clean(processName), windowTitle);
                    writer.WriteLine(line);
                }
                Thread.Sleep(8);
            }
        }
    }
}
'@

Add-Type -TypeDefinition $source
[SandboxKeyTrace]::Run($LogPath, $StopFile, $ParentPid)
