# Play League on Windows

[← Back to the front page](../README.md)

Windows 10 or 11, 64-bit, with the Microsoft Edge WebView2 Runtime (part of Windows 11 and most Windows 10 PCs).

1. Download `PlayLeague-Setup-<version>.exe` from [Releases](https://github.com/scerstt/PlayLeague/releases/latest).
2. Run it. The installer isn't code-signed, so Windows SmartScreen may say *Windows protected your PC*: click
   **More info → Run anyway**.
3. Plug the adapters in **before** installing and leave **Set up the USB adapters now** ticked. Play League drives
   the adapters itself through libusb, so they need Windows' generic **WinUSB** driver instead of their Wi-Fi
   driver. The installer lists every RTL8812BU plugged in and asks before it changes them; it warns when one looks
   like the PC's own Wi-Fi (then choose No). A new adapter later: Start menu → **Play League - Set up adapters**. An
   adapter set to WinUSB no longer works as a Wi-Fi card until its Wi-Fi driver is reinstalled. Don't use Zadig for
   this: with every device listed, one wrong pick replaces the driver of the PC's own Wi-Fi, Bluetooth or keyboard. If an adapter stops working after a Windows update, see
   [below](#adapter-stopped-working-after-a-windows-update).
4. Start Play League. The first time, a short guided setup checks the adapter and helps you get a picture (Settings →
   **Guided setup** opens it again). Then add your **Pilots** and put them in the slots: the pictures appear on **Live**.

**Updating:** run the new installer over the old version. Your pilots, results and settings stay.

Pilots, events, results and settings are kept in `%APPDATA%\Play League`. Uninstalling leaves them.

## Adapter stopped working after a Windows update

Windows Update sometimes puts a normal Wi-Fi driver on a receiver adapter. The adapter then shows **Wrong driver** or
**USB 2 · too slow** and gives no picture. These steps remove that driver and put the receiver driver back. They take
about 5 minutes.

**Easier in the app:** open **Adapters & scan** → **Adapter not working?** → **Wrong driver**. It has the same steps, with
a box for your driver file that fills in the commands for you.

### Step 1: Open Terminal as administrator

1. Right-click the **Start** button.
2. Click **Terminal (Admin)**. On Windows 10 it is called **Windows PowerShell (Admin)**.
3. Click **Yes** when Windows asks. Keep this window open: every command below goes into it.

### Step 2: Check which driver the adapter has

1. Plug in all your receiver adapters.
2. Copy this, paste it into Terminal and press **Enter**:

   ```powershell
   Get-CimInstance Win32_PnPSignedDriver | Where-Object DeviceID -match 'VID_0BDA&PID_B812|VID_2357&PID_(0115|0116|012D|0138)' | Format-List DeviceName, DriverProviderName, DriverVersion, InfName
   ```

3. Look at **DriverProviderName** for each adapter:

   | You see | What to do |
   |---|---|
   | `libwdi` | This adapter has the right driver. If they all say libwdi, the driver is not the problem: stop here and try another USB 3 port |
   | Anything else, usually `Realtek` | This adapter has the wrong driver. Find its **InfName**, for example `oem106.inf`, and go to step 3 |
   | Nothing at all | Windows does not see an RTL8812BU adapter. Plug it into another USB port and run the command again |

### Step 3: Write down the driver file

Write down the **InfName** of the adapter with the wrong driver. The number is different on every PC, so don't use one
from a video or from someone else. In steps 4 and 5, put yours in place of `oemNN.inf`.

- **Never** use the InfName of an adapter that says `libwdi`: that is the receiver driver.
- If the InfName does not start with `oem`, it is Windows' own copy and can't be removed: go to step 6.

### Step 4: Check that nothing else uses it

**Don't skip this on a laptop.** A few laptops have Wi-Fi inside that uses the same driver.

1. **Unplug every receiver adapter.** Leave everything else plugged in.
2. Put your file in place of `oemNN.inf`, then run this in Terminal:

   ```powershell
   Get-CimInstance Win32_PnPSignedDriver | Where-Object InfName -eq 'oemNN.inf' | Format-List DeviceName, DeviceID
   ```

   | You see | What to do |
   |---|---|
   | Nothing at all | Only your receivers use this driver. **Plug them back in** and go to step 5 |
   | Any device | **Stop. Don't do step 5.** That device needs this driver: it is this PC's own Wi-Fi or another Wi-Fi adapter. Plug the receivers back in and go to step 6 |

### Step 5: Remove the wrong driver

1. Close Play League.
2. Put your file in place of `oemNN.inf`, then run this in Terminal:

   ```powershell
   pnputil /delete-driver oemNN.inf /uninstall /force
   ```

   | You see | What to do |
   |---|---|
   | Driver package deleted | Go to step 6 |
   | Access is denied | Terminal was not opened as administrator. Do step 1 again, then this step |
   | The file can't be found | The number is wrong or has changed. Do steps 2 and 3 again |

### Step 6: Put the receiver driver back

1. Check that Play League is closed and your receiver adapters are plugged in.
2. Open the **Start** menu, type **Set up adapters** and open **Play League - Set up adapters**. Click **Yes** when Windows
   asks.
3. It lists the adapters it found. Press **Y**. If it warns that one looks like this PC's own Wi-Fi, press **Enter** to
   leave everything as it is.
4. When it says **Done**, unplug the adapters and plug them back in.

### Step 7: Check that it worked

1. Start Play League and open **Adapters & scan**.
2. Look at the **Link** column:

   | You see | What to do |
   |---|---|
   | USB 3 | Fixed |
   | Wrong driver | Windows had a second copy of the Wi-Fi driver. Do the steps again from step 2: the InfName will be a different one |
   | USB 2 · too slow | The driver is right now, but the port is too slow. Plug the adapter straight into another USB 3 port |

### If it keeps coming back

Windows Update may install the driver again. On **Windows Pro** you can stop that. It also stops all other driver updates
from Windows Update, so it is your choice. Windows Home has no such setting: do the steps again if it happens.

1. Open the **Start** menu, type **gpedit.msc** and press **Enter**.
2. Open **Computer Configuration → Administrative Templates → Windows Components → Windows Update → Manage updates offered
   from Windows Update**.
3. Open **Do not include drivers with Windows Updates**, choose **Enabled** and click **OK**.

### If this PC's own Wi-Fi stopped working

Nothing is broken: it only needs its driver back.

1. Get online another way: a network cable, or a phone on a USB cable with **USB tethering** on.
2. Unplug the receiver adapters.
3. Right-click the **Start** button and open **Device Manager**.
4. Look under **Universal Serial Bus devices**. If the Wi-Fi card is there, right-click it, choose **Uninstall device**,
   tick the box that also removes its driver, and click **Uninstall**.
5. Click **Action → Scan for hardware changes**. Windows often finds the Wi-Fi driver by itself.
6. Still no Wi-Fi? Open **Settings → Windows Update → Advanced options → Optional updates → Driver updates**, or get the
   Wi-Fi driver from the laptop maker's support page.
