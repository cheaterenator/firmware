// meshtasticd config.yaml generator for Linux, OpenWrt, macOS and Windows hosts.
//
// One-file WinForms tool. Build with build.ps1 (uses the C# compiler that ships with the
// .NET Framework 4.x in every Windows 10/11, so nothing has to be installed). The language
// level is C# 5 on purpose: that is what csc.exe from v4.0.30319 understands.
//
// The key list mirrors loadConfig()/applyConfig() in src/platform/portduino/PortduinoGlue.cpp
// and the schema in src/platform/portduino/ConfigCheck.cpp. When meshtasticd learns a new key,
// add it to Schema below too.

using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.RegularExpressions;
using System.Windows.Forms;

[assembly: System.Reflection.AssemblyTitle("meshtasticd config generator")]
[assembly: System.Reflection.AssemblyProduct("meshtasticd config generator")]
[assembly: System.Reflection.AssemblyVersion("1.0.0.0")]

namespace MeshtasticdConfigGen
{
    [Flags]
    enum Plat
    {
        None = 0,
        Linux = 1,
        OpenWrt = 2,
        MacOS = 4,
        Windows = 8,
        LinuxLike = Linux | OpenWrt,
        Unix = Linux | OpenWrt | MacOS,
        All = Linux | OpenWrt | MacOS | Windows
    }

    enum FT { Str, Int, Bool, Combo, Pin, List, KeyVal, RfSwitch, ButtonMap, Sensors }

    enum ListItem { Plain, Pin, NodeNum, Int }

    class Field
    {
        public string Page;
        public string[] Path;
        public FT Type;
        public Plat Plats = Plat.All;
        public string[] Options;
        public string Default = "";
        public string Help = "";
        public bool Flow;           // List: emit as [a, b]
        public ListItem Item;       // List: how each line is read
        public bool StringValue;    // Combo: always a text value (quote true/null...)
        public string FullKey { get { return string.Join(".", Path); } }
        public string Key { get { return Path[Path.Length - 1]; } }
        public string Section { get { return Path[0]; } }
    }

    static class PlatInfo
    {
        public static readonly Plat[] Order = { Plat.Linux, Plat.OpenWrt, Plat.MacOS, Plat.Windows };

        public static string Name(Plat p)
        {
            switch (p) {
            case Plat.Linux: return "Linux (Debian / Ubuntu / Raspberry Pi OS / Armbian)";
            case Plat.OpenWrt: return "OpenWrt";
            case Plat.MacOS: return "macOS";
            case Plat.Windows: return "Windows";
            }
            return p.ToString();
        }

        public static string Short(Plat p)
        {
            switch (p) {
            case Plat.Linux: return "Linux";
            case Plat.OpenWrt: return "OpenWrt";
            case Plat.MacOS: return "macOS";
            case Plat.Windows: return "Windows";
            }
            return p.ToString();
        }

        public static string List(Plat set)
        {
            var names = new List<string>();
            foreach (var p in Order)
                if ((set & p) != 0)
                    names.Add(Short(p));
            return string.Join(", ", names);
        }
    }

    // -------------------------------------------------------------------------------------
    // Schema: every key meshtasticd reads, in the order the generated file lists them.
    // -------------------------------------------------------------------------------------
    static class Schema
    {
        public const string P_LORA = "LoRa – radio";
        public const string P_PINS = "LoRa – piny / RF switch";
        public const string P_GEN = "Ogólne";
        public const string P_CFG = "Config / Security";
        public const string P_LOG = "Logowanie";
        public const string P_IO = "GPS / Serial / I2C / GPIO";
        public const string P_DISP = "Wyświetlacz";
        public const string P_HUB = "HUB75";
        public const string P_INPUT = "Dotyk / wejście";
        public const string P_SRV = "Usługi";
        public const string P_SENS = "Czujniki";
        public const string P_META = "WisBlock / Meta";

        public static readonly string[] Pages = { P_LORA, P_PINS, P_GEN, P_CFG, P_LOG, P_IO, P_DISP, P_HUB, P_INPUT, P_SRV, P_SENS, P_META };

        public static readonly string[] LoraModules = { "auto", "sim", "sx1262", "sx1268", "LLCC68", "sx1280", "RF95", "lr1110", "lr1120", "lr1121", "lr2021", "transparent" };
        public static readonly string[] Panels = { "X11", "FB", "ST7789", "ST7735", "ST7735S", "ST7796", "ILI9341", "ILI9342", "ILI9486", "ILI9488", "HX8357D", "HUB75" };
        public static readonly string[] RfModes = { "MODE_STBY", "MODE_RX", "MODE_TX", "MODE_TX_HP", "MODE_TX_HF", "MODE_RX_HF", "MODE_GNSS", "MODE_WIFI" };
        public static readonly string[] Actions = { "select", "cancel", "back", "up", "down", "left", "right", "user", "userpress" };
        public static readonly string[] SensorTypes = {
            "temperature", "relative_humidity", "barometric_pressure", "gas_resistance", "voltage", "current", "iaq", "distance",
            "lux", "white_lux", "ir_lux", "uv_lux", "wind_direction", "wind_speed", "weight", "wind_gust", "wind_lull", "radiation",
            "rainfall_1h", "rainfall_24h", "soil_moisture", "soil_temperature",
            "adc_voltage_ch0", "adc_voltage_ch1", "adc_voltage_ch2", "adc_voltage_ch3", "adc_voltage_ch4", "adc_voltage_ch5",
            "adc_voltage_ch6", "adc_voltage_ch7",
            "one_wire_temperature_ch0", "one_wire_temperature_ch1", "one_wire_temperature_ch2", "one_wire_temperature_ch3",
            "one_wire_temperature_ch4", "one_wire_temperature_ch5", "one_wire_temperature_ch6", "one_wire_temperature_ch7",
            "lightning_strike_count_1h", "lightning_distance_km",
            "pm10_standard", "pm25_standard", "pm40_standard", "pm100_standard", "pm10_environmental", "pm25_environmental",
            "pm100_environmental", "particles_03um", "particles_05um", "particles_10um", "particles_25um", "particles_40um",
            "particles_50um", "particles_100um", "particles_tps", "co2", "co2_temperature", "co2_humidity", "form_formaldehyde",
            "form_humidity", "form_temperature", "pm_temperature", "pm_humidity", "pm_voc_idx", "pm_nox_idx" };

        public static readonly List<Field> Fields = new List<Field>();
        public static readonly Dictionary<string, Field> ByKey = new Dictionary<string, Field>();

        static string[] O(params string[] o) { return o; }

        static Field Add(string page, string path, FT type, Plat plats, string def, string[] opts, string help)
        {
            var f = new Field { Page = page, Path = path.Split('.'), Type = type, Plats = plats, Default = def ?? "", Options = opts, Help = help };
            Fields.Add(f);
            ByKey[f.FullKey] = f;
            return f;
        }

        static Field Pin(string page, string path, Plat plats, string help)
        {
            return Add(page, path, FT.Pin, plats, "", null, help);
        }

        static Schema()
        {
            const string chPins = " Przy spidev: ch341 to numer linii D0–D7 mostka (CS 0, Reset 2, IRQ 6...).";

            // ---- Meta (read by packaging / menu tooling, not by meshtasticd itself) ----
            Add(P_META, "Meta.name", FT.Str, Plat.All, "", null, "Nazwa konfiguracji (pliki w available.d / config.d). meshtasticd jej nie czyta.");
            Add(P_META, "Meta.support", FT.Combo, Plat.All, "community", O("official", "community", "deprecated"), "Status wsparcia sprzętu (informacyjnie).").StringValue = true;
            var compat = Add(P_META, "Meta.compatible", FT.List, Plat.All, "", null, "Lista zgodnych hostów, po jednym w linii (np. raspberry-pi, usb, openwrt_one).");
            compat.Item = ListItem.Plain;

            // ---- Lora ----
            Add(P_LORA, "Lora.Module", FT.Combo, Plat.All, "auto", LoraModules,
                "Układ radia. Nazwa porównywana dokładnie (RF95 i LLCC68 wielkimi literami). auto = autodetekcja (CH341 USB, EEPROM HAT-a), sim = symulacja bez radia, transparent = radio innego węzła Meshtastic.");
            Add(P_LORA, "Lora.spidev", FT.Combo, Plat.All, "spidev0.0", O("ch341", "spidev0.0", "spidev0.1", "spidev1.0", "spidev1.1", "spidev2.0"),
                "Magistrala SPI radia. Linux/OpenWrt: /dev/spidevX.Y (prefiks /dev/ dopisywany automatycznie). Windows i macOS: wyłącznie ch341 (mostek USB-SPI). Domyślnie spidev0.0.").StringValue = true;
            Add(P_LORA, "Lora.spiSpeed", FT.Int, Plat.All, "2000000", null, "Zegar SPI w Hz (domyślnie 2000000).");
            Add(P_LORA, "Lora.gpiochip", FT.Int, Plat.LinuxLike, "0", null, "Domyślny gpiochip dla pinów podanych samym numerem (Raspberry Pi 5: 4, Femtofox: 1). Domyślnie 0.");
            Add(P_LORA, "Lora.USB_VID", FT.Int, Plat.All, "0x1A86", null, "VID mostka CH341 (tylko spidev: ch341). Domyślnie 0x1A86.");
            Add(P_LORA, "Lora.USB_PID", FT.Int, Plat.All, "0x5512", null, "PID mostka CH341 (tylko spidev: ch341). Domyślnie 0x5512.");
            Add(P_LORA, "Lora.USB_Serialnum", FT.Str, Plat.All, "", null, "Numer seryjny CH341 – wybór konkretnego radia, gdy podłączonych jest kilka.");
            Add(P_LORA, "Lora.TransparentDevice", FT.Str, Plat.Unix, "/dev/ttyACM0", null,
                "Dla Module: transparent – port szeregowy węzła (/dev/ttyACM0) albo host[:port] jego API TCP (domyślnie 4403). Adres IPv6 w nawiasach: \"[fe80::1]:4403\". Niedostępne w kompilacji Windows.");
            Add(P_LORA, "Lora.DIO2_AS_RF_SWITCH", FT.Bool, Plat.All, "true", null, "SX126x: DIO2 steruje przełącznikiem antenowym (większość modułów E22/Core1262).");
            Add(P_LORA, "Lora.DIO3_TCXO_VOLTAGE", FT.Combo, Plat.All, "true", O("true", "false", "1.6", "1.7", "1.8", "2.2", "2.4", "2.7", "3.0", "3.3"),
                "Zasilanie TCXO z DIO3: true = 1.8 V albo napięcie w woltach. false/0 = nie sterować DIO3.");
            Add(P_LORA, "Lora.DIO3_TCXO_DELAY_US", FT.Int, Plat.All, "1000", null, "Czas rozruchu TCXO w µs (SX126x/LR11xx). Domyślnie 1000 (RadioLib: 5000).");
            Add(P_LORA, "Lora.TCXO_OPTIONAL", FT.Bool, Plat.All, "true", null,
                "Próbuj obu oscylatorów (TCXO i kwarc) – gdy nie wiadomo, który jest wlutowany. Tylko SX126x / LLCC68 / LR11x0 / LR2021.");
            Add(P_LORA, "Lora.IRQ_DIO_NUM", FT.Combo, Plat.All, "9", O("5", "6", "7", "8", "9", "10", "11"),
                "LR2021: DIO, na którym radio zgłasza przerwanie (DIO5–DIO11, domyślnie DIO5). Nie może być pinem z rfswitch_table.");
            Add(P_LORA, "Lora.LR2021_IRQ_DIO_NUM", FT.Combo, Plat.All, "9", O("5", "6", "7", "8", "9", "10", "11"),
                "Starsza pisownia IRQ_DIO_NUM – czytana tylko, gdy IRQ_DIO_NUM nie ma. Lepiej użyć IRQ_DIO_NUM.");
            Add(P_LORA, "Lora.SX126X_MAX_POWER", FT.Int, Plat.All, "22", null, "Limit mocy SX126x w dBm (np. 8 dla modułów ze wzmacniaczem). Domyślnie 22.");
            Add(P_LORA, "Lora.SX128X_MAX_POWER", FT.Int, Plat.All, "13", null, "Limit mocy SX128x w dBm. Domyślnie 13.");
            Add(P_LORA, "Lora.LR1110_MAX_POWER", FT.Int, Plat.All, "22", null, "Limit mocy LR1110 w dBm. Domyślnie 22.");
            Add(P_LORA, "Lora.LR1120_MAX_POWER", FT.Int, Plat.All, "13", null, "Limit mocy LR1120/LR1121 (2.4 GHz) w dBm. Domyślnie 13.");
            Add(P_LORA, "Lora.LR2021_MAX_POWER", FT.Int, Plat.All, "22", null, "Limit mocy LR2021 (sub-GHz) w dBm. Domyślnie 22.");
            Add(P_LORA, "Lora.LR2021_MAX_POWER_HF", FT.Int, Plat.All, "12", null, "Limit mocy LR2021 (2.4 GHz) w dBm. Domyślnie 12.");
            Add(P_LORA, "Lora.RF95_MAX_POWER", FT.Int, Plat.All, "20", null, "Limit mocy RF95/SX127x w dBm. Domyślnie 20.");
            var gain = Add(P_LORA, "Lora.TX_GAIN_LORA", FT.List, Plat.All, "", null,
                "Tabela wzmocnienia PA (dB) – liczby oddzielone przecinkami lub w osobnych liniach, maks. 22 punkty. Jedna liczba = stałe wzmocnienie.");
            gain.Flow = true;
            gain.Item = ListItem.Int;
            var ignore = Add(P_LORA, "Lora.IgnoreRelayNodes", FT.List, Plat.All, "", null,
                "Tylko do testów: odrzucaj ramki przekazane przez te węzły. Po jednym w linii: 0xea618fb4, !a28e145b lub dziesiętnie.");
            ignore.Flow = true;
            ignore.Item = ListItem.NodeNum;
            Pin(P_PINS, "Lora.CS", Plat.All, "Chip select (NSS) radia." + chPins);
            Pin(P_PINS, "Lora.IRQ", Plat.All, "Przerwanie radia (DIO1 w SX126x, DIO0 w RF95).");
            Pin(P_PINS, "Lora.Busy", Plat.All, "Linia BUSY (SX126x / SX128x / LR11xx).");
            Pin(P_PINS, "Lora.Reset", Plat.All, "Reset radia (NRST).");
            Pin(P_PINS, "Lora.TXen", Plat.All, "Pin włączania nadajnika / PA (moduły z zewnętrznym przełącznikiem).");
            Pin(P_PINS, "Lora.RXen", Plat.All, "Pin włączania odbiornika / LNA.");
            Pin(P_PINS, "Lora.SX126X_ANT_SW", Plat.All, "Pin zasilania/przełącznika anteny (np. Waveshare SX126x HAT: 6).");
            Pin(P_PINS, "Lora.GPIO_DETECT_PA", Plat.All, "Pin wykrywania wzmacniacza mocy (PA).");
            var en = Add(P_PINS, "Lora.Enable_Pins", FT.List, Plat.LinuxLike, "", null,
                "Piny ustawiane w stan wysoki przy starcie (zasilanie modułu). Po jednym w linii: \"pin\" albo \"pin,gpiochip,line\".");
            en.Item = ListItem.Pin;
            Add(P_PINS, "Lora.rfswitch_table", FT.RfSwitch, Plat.All, "", null,
                "Tabela przełącznika RF (tylko LR11x0 i LR2021). Wiersz pins: do 5 DIO (LR11x0: DIO5/6/7/8/10, LR2021: DIO5–11). Wiersze MODE_*: poziom każdego pinu. Brakujący tryb = wszystkie piny LOW.");

            // ---- GPIO (old section) ----
            Pin(P_IO, "GPIO.User", Plat.LinuxLike, "Przestarzałe miejsce przycisku użytkownika – lepiej Input.User.");
            var extra = Add(P_IO, "GPIO.ExtraPins", FT.List, Plat.LinuxLike, "", null,
                "Dodatkowe piny GPIO zajmowane przez meshtasticd (np. dla Remote Hardware). Po jednym w linii: \"pin\" albo \"pin,gpiochip,line\".");
            extra.Item = ListItem.Pin;

            // ---- GPS / Serial / I2C ----
            Add(P_IO, "GPS.SerialPath", FT.Combo, Plat.Unix, "/dev/ttyS0", O("/dev/ttyS0", "/dev/ttyAMA0", "/dev/serial0", "/dev/ttyUSB0", "/dev/ttyACM0", "/dev/cu.usbmodem1101"),
                "Port szeregowy odbiornika GPS (NMEA). W kompilacji Windows port szeregowy nie działa – użyj gpsd.").StringValue = true;
            Add(P_IO, "GPS.GpsdHost", FT.Str, Plat.All, "localhost", null, "Pobieraj pozycję z demona gpsd zamiast z portu (ma pierwszeństwo przed SerialPath).");
            Add(P_IO, "GPS.GpsdPort", FT.Int, Plat.All, "2947", null, "Port TCP gpsd (1–65535, domyślnie 2947).");
            Add(P_IO, "SerialModule.Path", FT.Combo, Plat.Unix, "/dev/ttyUSB1", O("/dev/ttyUSB1", "/dev/ttyS1", "pty:/tmp/meshserial"),
                "Port dla Serial Module. pty:<ścieżka> tworzy wirtualny port i dowiązanie pod podaną ścieżką. Brak w Windows.").StringValue = true;
            Add(P_IO, "I2C.I2CDevice", FT.Combo, Plat.LinuxLike, "/dev/i2c-1", O("/dev/i2c-0", "/dev/i2c-1", "/dev/i2c-2", "/dev/i2c-3"),
                "Magistrala I2C dla czujników/ekranów I2C (wykrywane automatycznie). Puste = brak.").StringValue = true;

            // ---- Display ----
            Add(P_DISP, "Display.Panel", FT.Combo, Plat.All, "X11", Panels,
                "Typ ekranu. X11 = okno (Linux: X11, Windows/macOS: okno SDL w kompilacjach z GUI), FB = framebuffer, HUB75 = matryca LED (Raspberry Pi), reszta = panele SPI.").StringValue = true;
            Add(P_DISP, "Display.spidev", FT.Combo, Plat.LinuxLike, "spidev0.1", O("spidev0.0", "spidev0.1", "spidev1.0", "spidev1.1"),
                "Magistrala SPI ekranu (domyślnie ta sama co radia).").StringValue = true;
            Add(P_DISP, "Display.BusFrequency", FT.Int, Plat.LinuxLike, "40000000", null, "Zegar SPI ekranu w Hz (domyślnie 40000000).");
            Add(P_DISP, "Display.Width", FT.Int, Plat.All, "320", null, "Szerokość w pikselach.");
            Add(P_DISP, "Display.Height", FT.Int, Plat.All, "240", null, "Wysokość w pikselach.");
            Add(P_DISP, "Display.Invert", FT.Bool, Plat.All, "true", null, "Odwrócenie kolorów panelu.");
            Add(P_DISP, "Display.Rotate", FT.Bool, Plat.All, "true", null, "Zamiana szerokości z wysokością (obrót o 90°).");
            Add(P_DISP, "Display.OffsetX", FT.Int, Plat.All, "0", null, "Przesunięcie obrazu w poziomie.");
            Add(P_DISP, "Display.OffsetY", FT.Int, Plat.All, "0", null, "Przesunięcie obrazu w pionie.");
            Add(P_DISP, "Display.OffsetRotate", FT.Int, Plat.All, "1", null, "Dodatkowy obrót 0–3 (domyślnie 1; dla okna X11/SDL zwykle 0).");
            Add(P_DISP, "Display.RGBOrder", FT.Bool, Plat.LinuxLike, "true", null, "Kolejność BGR zamiast RGB.");
            Pin(P_DISP, "Display.DC", Plat.LinuxLike, "Pin Data/Command panelu SPI.");
            Pin(P_DISP, "Display.CS", Plat.LinuxLike, "Pin chip select panelu SPI.");
            Pin(P_DISP, "Display.Backlight", Plat.LinuxLike, "Pin podświetlenia.");
            Add(P_DISP, "Display.BacklightInvert", FT.Bool, Plat.LinuxLike, "true", null, "Podświetlenie aktywne stanem niskim.");
            Pin(P_DISP, "Display.BacklightPWMChannel", Plat.LinuxLike, "Kanał PWM podświetlenia.");
            Pin(P_DISP, "Display.Reset", Plat.LinuxLike, "Pin resetu panelu.");

            // ---- HUB75 ----
            Add(P_HUB, "Display.HUB75.HardwareMapping", FT.Combo, Plat.Linux, "regular", O("regular", "adafruit-hat", "adafruit-hat-pwm", "regular-pi1", "classic", "classic-pi1", "compute-module"),
                "Mapowanie pinów biblioteki rpi-rgb-led-matrix (wymaga Display.Panel: HUB75, roota, dtparam=audio=off).").StringValue = true;
            Add(P_HUB, "Display.HUB75.Rows", FT.Int, Plat.Linux, "64", null, "Wiersze pikseli na panel (32 / 64).");
            Add(P_HUB, "Display.HUB75.Cols", FT.Int, Plat.Linux, "64", null, "Kolumny pikseli na panel.");
            Add(P_HUB, "Display.HUB75.ChainLength", FT.Int, Plat.Linux, "1", null, "Liczba paneli w łańcuchu (szerokość = Cols × ChainLength).");
            Add(P_HUB, "Display.HUB75.Parallel", FT.Int, Plat.Linux, "1", null, "Równoległe łańcuchy (wysokość = Rows × Parallel).");
            Add(P_HUB, "Display.HUB75.PWMBits", FT.Int, Plat.Linux, "11", null, "Bity PWM (mniej = szybsze odświeżanie, mniej kolorów).");
            Add(P_HUB, "Display.HUB75.PWMLSBNanoseconds", FT.Int, Plat.Linux, "130", null, "Czas najmłodszego bitu PWM w ns.");
            Add(P_HUB, "Display.HUB75.Brightness", FT.Int, Plat.Linux, "100", null, "Jasność w procentach 1–100.");
            Add(P_HUB, "Display.HUB75.ScanMode", FT.Int, Plat.Linux, "0", null, "0 = progresywny, 1 = z przeplotem.");
            Add(P_HUB, "Display.HUB75.RowAddressType", FT.Int, Plat.Linux, "0", null, "0 = domyślny, 1 = adresowanie AB (część paneli 64×64).");
            Add(P_HUB, "Display.HUB75.Multiplexing", FT.Int, Plat.Linux, "0", null, "0 = bezpośredni, 1 = stripe, 2 = checker...");
            Add(P_HUB, "Display.HUB75.DisableHardwarePulsing", FT.Bool, Plat.Linux, "true", null, "Wyłącz sprzętowe PWM (gdy nie można wyłączyć audio).");
            Add(P_HUB, "Display.HUB75.ShowRefreshRate", FT.Bool, Plat.Linux, "true", null, "Wypisuj częstotliwość odświeżania.");
            Add(P_HUB, "Display.HUB75.InverseColors", FT.Bool, Plat.Linux, "true", null, "Odwróć kolory.");
            Add(P_HUB, "Display.HUB75.RGBSequence", FT.Combo, Plat.Linux, "RGB", O("RGB", "RBG", "GRB", "GBR", "BRG", "BGR"), "Kolejność kolorów diod.").StringValue = true;
            Add(P_HUB, "Display.HUB75.PixelMapper", FT.Str, Plat.Linux, "", null, "Mapowanie pikseli, np. U-mapper;Rotate:90.");
            Add(P_HUB, "Display.HUB75.PanelType", FT.Combo, Plat.Linux, "FM6126A", O("FM6126A", "FM6127"), "Typ sterownika wymagający specjalnej inicjalizacji.").StringValue = true;
            Add(P_HUB, "Display.HUB75.LimitRefreshRateHz", FT.Int, Plat.Linux, "0", null, "Limit odświeżania w Hz (0 = bez limitu).");
            Add(P_HUB, "Display.HUB75.GPIOSlowdown", FT.Int, Plat.Linux, "1", null, "Spowolnienie GPIO (więcej dla szybszych Pi / długich kabli).");

            // ---- Touchscreen ----
            Add(P_INPUT, "Touchscreen.Module", FT.Combo, Plat.LinuxLike, "XPT2046", O("XPT2046", "STMPE610", "GT911", "FT5x06"), "Kontroler dotyku.").StringValue = true;
            Add(P_INPUT, "Touchscreen.spidev", FT.Combo, Plat.LinuxLike, "spidev0.0", O("spidev0.0", "spidev0.1", "spidev1.0"), "Magistrala SPI dotyku (domyślnie ta sama co ekranu).").StringValue = true;
            Add(P_INPUT, "Touchscreen.BusFrequency", FT.Int, Plat.LinuxLike, "1000000", null, "Zegar SPI dotyku w Hz (domyślnie 1000000).");
            Add(P_INPUT, "Touchscreen.I2CAddr", FT.Int, Plat.LinuxLike, "0x38", null, "Adres I2C kontrolera (GT911 / FT5x06), np. 0x38.");
            Add(P_INPUT, "Touchscreen.Rotate", FT.Int, Plat.LinuxLike, "1", null, "Obrót dotyku 0–3 (domyślnie jak ekran).");
            Pin(P_INPUT, "Touchscreen.CS", Plat.LinuxLike, "Pin chip select dotyku (wymagany dla SPI).");
            Pin(P_INPUT, "Touchscreen.IRQ", Plat.LinuxLike, "Pin przerwania dotyku.");

            // ---- Input ----
            Add(P_INPUT, "Input.KeyboardDevice", FT.Str, Plat.LinuxLike, "/dev/input/by-id/usb-_Raspberry_Pi_Internal_Keyboard-event-kbd", null, "Klawiatura evdev.");
            Add(P_INPUT, "Input.PointerDevice", FT.Str, Plat.LinuxLike, "/dev/input/event0", null, "Mysz / wskaźnik evdev (MUI).");
            Add(P_INPUT, "Input.JoystickDevice", FT.Str, Plat.LinuxLike, "/dev/input/by-id/usb-0079_USB_Gamepad-event-joystick", null, "Gamepad evdev – D-pad steruje kierunkami.");
            Add(P_INPUT, "Input.JoystickButtons", FT.ButtonMap, Plat.LinuxLike, "", null,
                "Akcja → kody przycisków evdev (hex 0x121 lub dziesiętnie, kilka po przecinku). Bez tej sekcji: select=0x121, cancel=0x122. Kody sprawdzisz programem evtest.");
            Add(P_INPUT, "Input.ArcadeBonnet", FT.Int, Plat.LinuxLike, "0x26", null, "Adafruit Arcade Bonnet: adres MCP23017 (0x20–0x27, fabrycznie 0x26). Wymaga I2C.I2CDevice.");
            Add(P_INPUT, "Input.ArcadeBonnetButtons", FT.ButtonMap, Plat.LinuxLike, "", null, "Akcja → przyciski bonnetu 1A–1F (kilka po przecinku). Domyślnie 1A,1C,1F = select; 1B,1D,1E = cancel.");
            Add(P_INPUT, "Input.TrackballDirection", FT.Combo, Plat.LinuxLike, "RISING", O("RISING", "FALLING"), "Zbocze impulsów trackballa.").StringValue = true;
            Pin(P_INPUT, "Input.User", Plat.LinuxLike, "Przycisk użytkownika.");
            Pin(P_INPUT, "Input.TrackballUp", Plat.LinuxLike, "Trackball / joystick – góra.");
            Pin(P_INPUT, "Input.TrackballDown", Plat.LinuxLike, "Trackball / joystick – dół.");
            Pin(P_INPUT, "Input.TrackballLeft", Plat.LinuxLike, "Trackball / joystick – lewo.");
            Pin(P_INPUT, "Input.TrackballRight", Plat.LinuxLike, "Trackball / joystick – prawo.");
            Pin(P_INPUT, "Input.TrackballPress", Plat.LinuxLike, "Trackball / joystick – naciśnięcie.");

            // ---- Logging ----
            Add(P_LOG, "Logging.LogLevel", FT.Combo, Plat.All, "info", O("trace", "debug", "info", "warn", "error"), "Poziom logowania.").StringValue = true;
            Add(P_LOG, "Logging.TraceFile", FT.Str, Plat.All, "/var/log/meshtasticd.json", null, "Plik śladu (trace) wszystkich pakietów w JSON.");
            Add(P_LOG, "Logging.JSONFile", FT.Str, Plat.All, "/packets.json", null, "Plik JSON z odebranymi, zdekodowanymi pakietami.");
            Add(P_LOG, "Logging.JSONFileRotate", FT.Int, Plat.All, "60", null, "Rotacja JSONFile co N minut (0 = bez rotacji).");
            Add(P_LOG, "Logging.JSONFilter", FT.Combo, Plat.All, "position", O("textmessage", "telemetry", "nodeinfo", "position", "waypoint", "neighborinfo", "traceroute", "detection", "paxcounter", "remotehardware"),
                "Zapisuj do JSONFile tylko ten typ pakietu (nazwa albo numer portu).");
            Add(P_LOG, "Logging.AsciiLogs", FT.Bool, Plat.All, "true", null, "Logi bez kolorów ANSI (domyślnie: gdy wyjście nie jest terminalem). Zła wartość = meshtasticd nie wystartuje.");

            // ---- Webserver ----
            Add(P_SRV, "Webserver.Port", FT.Int, Plat.Unix, "9443", null, "Port HTTPS serwera www i API HTTP. Wymaga kompilacji z libulfius (pakiety Linux; macOS: brew install ulfius). Brak w Windows.");
            Add(P_SRV, "Webserver.HTTPPort", FT.Int, Plat.Unix, "9080", null, "Dodatkowo zwykłe HTTP/WebSocket na tym porcie (wymaga Port).");
            Add(P_SRV, "Webserver.HTTPBindAll", FT.Bool, Plat.Unix, "false", null, "false = HTTPPort tylko na loopback; true = na wszystkich interfejsach, BEZ szyfrowania.");
            Add(P_SRV, "Webserver.RootPath", FT.Str, Plat.Unix, "/usr/share/meshtasticd/web", null, "Katalog plików klienta web.");
            Add(P_SRV, "Webserver.SSLKey", FT.Str, Plat.Unix, "/etc/meshtasticd/ssl/private_key.pem", null, "Klucz prywatny TLS (generowany, gdy brak).");
            Add(P_SRV, "Webserver.SSLCert", FT.Str, Plat.Unix, "/etc/meshtasticd/ssl/certificate.pem", null, "Certyfikat TLS (generowany, gdy brak).");

            // ---- Bluetooth ----
            Add(P_SRV, "Bluetooth.Enabled", FT.Bool, Plat.LinuxLike, "true", null, "Rozgłaszaj BLE przez BlueZ, jak inne urządzenia Meshtastic (tylko Linux z BlueZ).");
            Add(P_SRV, "Bluetooth.AdapterId", FT.Combo, Plat.LinuxLike, "hci0", O("hci0", "hci1", "hci2"), "Adapter BlueZ (hci + cyfry).").StringValue = true;

            // ---- HostMetrics ----
            Add(P_SRV, "HostMetrics.ReportInterval", FT.Int, Plat.All, "30", null, "Co ile minut wysyłać HostMetrics (0 = wyłączone). Pełne dane na Linuksie.");
            Add(P_SRV, "HostMetrics.Channel", FT.Int, Plat.All, "0", null, "Kanał (0–7) dla HostMetrics. Domyślnie główny.");
            Add(P_SRV, "HostMetrics.UserStringCommand", FT.Str, Plat.All, "cat /sys/firmware/devicetree/base/serial-number", null,
                "Polecenie powłoki, którego wynik idzie jako userString (Windows: cmd.exe, bez limitu czasu).");

            // ---- Sensors & peripherals ----
            Add(P_SENS, "Sensors", FT.Sensors, Plat.All, "", null,
                "Telemetria z poleceń: każde polecenie wypisuje jedną liczbę w jednostkach pola EnvironmentMetrics / AirQualityMetrics. Scale = mnożnik (sysfs zwykle 0.001). Polecenia zabijane po 2 s (poza Windows). Wymaga włączenia pomiarów w module Telemetry.");
            Add(P_SENS, "MAX31865.spidev", FT.Combo, Plat.LinuxLike, "spidev0.1", O("spidev0.0", "spidev0.1", "spidev1.0", "spidev1.1"), "MAX31865 (czujnik PT100/PT1000): magistrala SPI – wymagana, inna niż radia/ekranu.").StringValue = true;
            Add(P_SENS, "MAX31865.Wires", FT.Int, Plat.LinuxLike, "4", null, "Liczba przewodów RTD: 2, 3 lub 4.");
            Pin(P_SENS, "MAX31865.DRDY", Plat.LinuxLike, "Pin DRDY (opcjonalny).");
            Pin(P_SENS, "LIS3DH.INT1", Plat.LinuxLike, "Akcelerometr LIS3DH – pin INT1.");
            Pin(P_SENS, "LIS3DH.INT2", Plat.LinuxLike, "Akcelerometr LIS3DH – pin INT2.");

            // ---- Security ----
            var keys = Add(P_CFG, "Security.AdminKeys", FT.List, Plat.All, "", null,
                "Klucze publiczne administratorów (base64, 32 bajty), po jednym w linii, maks. 16. Błędny klucz = meshtasticd nie wystartuje.");
            keys.Item = ListItem.Plain;
            Add(P_CFG, "Security.DMShell", FT.Bool, Plat.LinuxLike, "false", null, "Zdalna powłoka przez mesh (tylko Linux) dla posiadaczy klucza admina. Domyślnie wyłączona.");

            // ---- Config ----
            Add(P_CFG, "Config.DisplayMode", FT.Combo, Plat.All, "TWOCOLOR", O("TWOCOLOR", "COLOR", "INVERTED", "DEFAULT"), "Wymuś interfejs: TWOCOLOR = BaseUI, COLOR = MUI.").StringValue = true;
            Add(P_CFG, "Config.EnableUDP", FT.Bool, Plat.All, "true", null, "Włącz UDP multicast (mesh przez LAN).");
            Add(P_CFG, "Config.StatusMessage", FT.Str, Plat.All, "", null, "Komunikat statusu węzła.");

            // ---- General ----
            Add(P_GEN, "General.MaxNodes", FT.Int, Plat.All, "200", null, "Maksymalna liczba węzłów w bazie (1–16000). Domyślnie 200.");
            Add(P_GEN, "General.MaxMessageQueue", FT.Int, Plat.All, "100", null, "Kolejka wiadomości do aplikacji. Domyślnie 100.");
            Add(P_GEN, "General.APIPort", FT.Int, Plat.All, "4403", null, "Port API TCP (1024–65535; inne wartości ignorowane). Domyślnie 4403; -p w linii poleceń ma pierwszeństwo.");
            Add(P_GEN, "General.ConfigDirectory", FT.Str, Plat.All, "/etc/meshtasticd/config.d/", null,
                "Katalog z dodatkowymi plikami *.yaml (nakładanymi po kolei). Katalog MUSI istnieć – inaczej meshtasticd kończy pracę.");
            Add(P_GEN, "General.AvailableDirectory", FT.Str, Plat.All, "/etc/meshtasticd/available.d/", null, "Katalog z gotowymi konfiguracjami sprzętu (dla Module: auto). Z ukośnikiem na końcu.");
            Add(P_GEN, "General.DataDirectory", FT.Str, Plat.All, "/etc/meshtasticd/data", null,
                "Katalog stanu węzła (ustawienia, kanały, baza węzłów, klucze). Domyślnie $HOME/.portduino/default; -d w linii poleceń ma pierwszeństwo. NIE w RAM: na OpenWrt /var to /tmp.");
            Add(P_GEN, "General.MACAddress", FT.Str, Plat.All, "AA:BB:CC:DD:EE:FF", null, "Stały adres MAC (= ID węzła). Nie razem z MACAddressSource.");
            Add(P_GEN, "General.MACAddressSource", FT.Combo, Plat.LinuxLike, "eth0", O("eth0", "end0", "wlan0", "br-lan", "eth1"),
                "Weź MAC z interfejsu sieciowego (/sys/class/net/<if>/address). Nie razem z MACAddress.").StringValue = true;

            // ---- WisBlock ----
            Add(P_META, "WisBlock.Host", FT.Combo, Plat.Linux, "raspberry-pi", O("raspberry-pi"), "Host WisBlock (plik host-*.yaml w available.d/wisblock).").StringValue = true;
            Add(P_META, "WisBlock.Carrier", FT.Combo, Plat.Linux, "rak6421", O("rak6421"), "Płyta nośna WisBlock.").StringValue = true;
            Add(P_META, "WisBlock.Slots", FT.KeyVal, Plat.Linux, "", null, "Moduły w gniazdach, po jednym w linii: \"IOExtSlot1: RAK13300\" lub \"IOExtSlot2: { Module: RAK12022, MAX31865: { Wires: 4 } }\".");
            Add(P_META, "WisBlock.SolderBridges", FT.KeyVal, Plat.Linux, "", null, "Mostki lutownicze, po jednym w linii: \"nazwa: open\" lub \"nazwa: closed\".");
        }
    }

    // -------------------------------------------------------------------------------------
    // Minimal YAML tree, parser (the subset config files use) and emitter.
    // -------------------------------------------------------------------------------------
    class YNode
    {
        public enum K { Scalar, Map, Seq }
        public K Kind;
        public string Text = "";
        public bool Quoted;   // a string by intent: quote it if it would otherwise read as something else
        public bool Plain;    // typed literal (number/bool): emit as written
        public bool Flow;
        public List<KeyValuePair<string, YNode>> Map;
        public List<YNode> Seq;

        public static YNode S(string text, bool plain)
        {
            return new YNode { Kind = K.Scalar, Text = text ?? "", Plain = plain, Quoted = !plain };
        }
        public static YNode NewMap() { return new YNode { Kind = K.Map, Map = new List<KeyValuePair<string, YNode>>() }; }
        public static YNode NewSeq(bool flow) { return new YNode { Kind = K.Seq, Seq = new List<YNode>(), Flow = flow }; }

        public bool IsScalar { get { return Kind == K.Scalar; } }
        public bool IsMap { get { return Kind == K.Map; } }
        public bool IsSeq { get { return Kind == K.Seq; } }
        public bool IsNull { get { return Kind == K.Scalar && !Quoted && (Text == "" || Text == "~" || Text == "null"); } }

        public YNode Get(string key)
        {
            if (Map == null) return null;
            foreach (var kv in Map)
                if (kv.Key == key) return kv.Value;
            return null;
        }

        public void Set(string key, YNode v)
        {
            for (int i = 0; i < Map.Count; i++)
                if (Map[i].Key == key) { Map[i] = new KeyValuePair<string, YNode>(key, v); return; }
            Map.Add(new KeyValuePair<string, YNode>(key, v));
        }

        public bool Remove(string key)
        {
            if (Map == null) return false;
            return Map.RemoveAll(kv => kv.Key == key) > 0;
        }

        public YNode GetPath(string[] path)
        {
            YNode n = this;
            foreach (var p in path) {
                if (n == null || !n.IsMap) return null;
                n = n.Get(p);
            }
            return n;
        }

        public void SetPath(string[] path, YNode v)
        {
            YNode n = this;
            for (int i = 0; i < path.Length - 1; i++) {
                var child = n.Get(path[i]);
                if (child == null || !child.IsMap) {
                    child = NewMap();
                    n.Set(path[i], child);
                }
                n = child;
            }
            n.Set(path[path.Length - 1], v);
        }

        public bool RemovePath(string[] path)
        {
            YNode n = this;
            for (int i = 0; i < path.Length - 1; i++) {
                if (n == null || !n.IsMap) return false;
                n = n.Get(path[i]);
            }
            return n != null && n.IsMap && n.Remove(path[path.Length - 1]);
        }

        public YNode Clone()
        {
            var c = new YNode { Kind = Kind, Text = Text, Quoted = Quoted, Plain = Plain, Flow = Flow };
            if (Map != null) c.Map = Map.Select(kv => new KeyValuePair<string, YNode>(kv.Key, kv.Value.Clone())).ToList();
            if (Seq != null) c.Seq = Seq.Select(s => s.Clone()).ToList();
            return c;
        }
    }

    class YamlError : Exception
    {
        public int Line;
        public YamlError(int line, string msg) : base("linia " + line + ": " + msg) { Line = line; }
    }

    static class Yaml
    {
        class Ln { public int No; public int Indent; public string Text; }

        // Problems that do not stop parsing (duplicate keys), from the last Parse() call.
        [ThreadStatic] public static List<string> Warnings;

        // ---------------- parser ----------------
        public static YNode Parse(string text)
        {
            Warnings = new List<string>();
            var lines = new List<Ln>();
            var raw = text.Replace("\r\n", "\n").Replace('\r', '\n').Split('\n');
            for (int i = 0; i < raw.Length; i++) {
                string s = raw[i];
                if (i == 0 && s.Length > 0 && s[0] == '\uFEFF') s = s.Substring(1);
                s = StripComment(s).TrimEnd();
                string t = s.Trim();
                if (t.Length == 0 || t == "---" || t == "..." || t.StartsWith("%")) continue;
                int ind = 0;
                while (ind < s.Length && s[ind] == ' ') ind++;
                if (ind < s.Length && s[ind] == '\t') throw new YamlError(i + 1, "tabulator we wcięciu (YAML wymaga spacji)");
                lines.Add(new Ln { No = i + 1, Indent = ind, Text = s.Substring(ind) });
            }
            if (lines.Count == 0) return YNode.NewMap();
            int pos = 0;
            var root = ParseBlock(lines, ref pos, lines[0].Indent);
            if (pos < lines.Count) throw new YamlError(lines[pos].No, "nieoczekiwane wcięcie");
            if (root.IsScalar && root.IsNull) return YNode.NewMap();
            if (!root.IsMap) throw new YamlError(lines[0].No, "dokument musi być mapą sekcji (Lora:, General: ...)");
            return root;
        }

        static string StripComment(string s)
        {
            bool sq = false, dq = false;
            for (int i = 0; i < s.Length; i++) {
                char c = s[i];
                if (dq) { if (c == '\\') i++; else if (c == '"') dq = false; continue; }
                if (sq) { if (c == '\'') sq = false; continue; }
                if (c == '"' && (i == 0 || " \t[{,:-".IndexOf(s[i - 1]) >= 0)) dq = true;
                else if (c == '\'' && (i == 0 || " \t[{,:-".IndexOf(s[i - 1]) >= 0)) sq = true;
                else if (c == '#' && (i == 0 || s[i - 1] == ' ' || s[i - 1] == '\t')) return s.Substring(0, i);
            }
            return s;
        }

        static bool IsSeqItem(string t) { return t == "-" || t.StartsWith("- "); }

        static YNode ParseBlock(List<Ln> L, ref int i, int indent)
        {
            if (IsSeqItem(L[i].Text)) return ParseSeq(L, ref i, indent);
            if (L[i].Text.StartsWith("[") || L[i].Text.StartsWith("{")) {
                int no = L[i].No;
                string flow = L[i].Text;
                i++;
                while (Unbalanced(flow) && i < L.Count && L[i].Indent >= indent) { flow += " " + L[i].Text.Trim(); i++; }
                return ParseInline(flow, no);
            }
            if (FindKeyColon(L[i].Text) < 0) {
                // A lone scalar on its own line (e.g. a continuation): take it as-is.
                var n = ParseInline(L[i].Text, L[i].No);
                i++;
                return n;
            }
            return ParseMap(L, ref i, indent);
        }

        // Index of the ':' that ends a mapping key, or -1.
        static int FindKeyColon(string t)
        {
            if (t.Length == 0) return -1;
            int i = 0;
            if (t[0] == '"' || t[0] == '\'') {
                char q = t[0];
                i = 1;
                while (i < t.Length) {
                    if (q == '"' && t[i] == '\\') { i += 2; continue; }
                    if (t[i] == q) { if (q == '\'' && i + 1 < t.Length && t[i + 1] == '\'') { i += 2; continue; } break; }
                    i++;
                }
                i++;
                while (i < t.Length && t[i] == ' ') i++;
                return (i < t.Length && t[i] == ':' && (i + 1 == t.Length || t[i + 1] == ' ')) ? i : -1;
            }
            if (t[0] == '[' || t[0] == '{') return -1;
            for (; i < t.Length; i++)
                if (t[i] == ':' && (i + 1 == t.Length || t[i + 1] == ' ')) return i;
            return -1;
        }

        static string UnquoteKey(string k)
        {
            k = k.Trim();
            if (k.Length >= 2 && (k[0] == '"' || k[0] == '\'')) return ParseInline(k, 0).Text;
            return k;
        }

        static YNode ParseMap(List<Ln> L, ref int i, int indent)
        {
            var map = YNode.NewMap();
            while (i < L.Count && L[i].Indent == indent && !IsSeqItem(L[i].Text)) {
                var ln = L[i];
                int c = FindKeyColon(ln.Text);
                if (c < 0) throw new YamlError(ln.No, "oczekiwano \"klucz: wartość\"");
                string key = UnquoteKey(ln.Text.Substring(0, c));
                string rest = ln.Text.Substring(c + 1).Trim();
                bool duplicate = map.Get(key) != null;
                if (duplicate) Warnings.Add("linia " + ln.No + ": powtórzony klucz '" + key + "' – yaml-cpp (i ten generator) używa PIERWSZEGO wystąpienia, to jest pomijane");
                i++;
                YNode val;
                if (rest.Length == 0) {
                    if (i < L.Count && (L[i].Indent > indent || (L[i].Indent == indent && IsSeqItem(L[i].Text))))
                        val = ParseBlock(L, ref i, L[i].Indent);
                    else
                        val = YNode.S("", true);
                } else if (rest == "|" || rest == ">" || rest == "|-" || rest == ">-" || rest == "|+" || rest == ">+") {
                    var parts = new List<string>();
                    while (i < L.Count && L[i].Indent > indent) { parts.Add(L[i].Text); i++; }
                    val = YNode.S(string.Join(rest[0] == '|' ? "\n" : " ", parts), false);
                } else {
                    // Flow collections may continue over several lines.
                    while (Unbalanced(rest) && i < L.Count && L[i].Indent > indent) { rest += " " + L[i].Text.Trim(); i++; }
                    val = ParseInline(rest, ln.No);
                }
                if (!duplicate) map.Map.Add(new KeyValuePair<string, YNode>(key, val));
            }
            return map;
        }

        static bool Unbalanced(string s)
        {
            if (s.Length == 0 || (s[0] != '[' && s[0] != '{')) return false;
            int depth = 0;
            bool sq = false, dq = false;
            foreach (char c in s) {
                if (dq) { if (c == '"') dq = false; continue; }
                if (sq) { if (c == '\'') sq = false; continue; }
                if (c == '"') dq = true;
                else if (c == '\'') sq = true;
                else if (c == '[' || c == '{') depth++;
                else if (c == ']' || c == '}') depth--;
            }
            return depth > 0;
        }

        static YNode ParseSeq(List<Ln> L, ref int i, int indent)
        {
            var seq = YNode.NewSeq(false);
            while (i < L.Count && L[i].Indent == indent && IsSeqItem(L[i].Text)) {
                var ln = L[i];
                string rest = ln.Text.Length > 1 ? ln.Text.Substring(1) : "";
                int off = 1;
                while (off < ln.Text.Length && ln.Text[off] == ' ') off++;
                rest = rest.Trim();
                if (rest.Length == 0) {
                    i++;
                    if (i < L.Count && L[i].Indent > indent) seq.Seq.Add(ParseBlock(L, ref i, L[i].Indent));
                    else seq.Seq.Add(YNode.S("", true));
                } else if (FindKeyColon(rest) >= 0) {
                    // "- key: value" starts a mapping whose keys line up after the dash.
                    L[i] = new Ln { No = ln.No, Indent = indent + off, Text = rest };
                    seq.Seq.Add(ParseMap(L, ref i, indent + off));
                } else {
                    i++;
                    while (Unbalanced(rest) && i < L.Count && L[i].Indent > indent) { rest += " " + L[i].Text.Trim(); i++; }
                    seq.Seq.Add(ParseInline(rest, ln.No));
                }
            }
            return seq;
        }

        public static YNode ParseInline(string s, int lineNo)
        {
            int p = 0;
            var n = ParseFlow(s, ref p, lineNo, false);
            SkipWs(s, ref p);
            if (p < s.Length) throw new YamlError(lineNo, "nieoczekiwany tekst: " + s.Substring(p));
            return n;
        }

        static void SkipWs(string s, ref int p) { while (p < s.Length && (s[p] == ' ' || s[p] == '\t')) p++; }

        static YNode ParseFlow(string s, ref int p, int lineNo, bool inFlow)
        {
            SkipWs(s, ref p);
            if (p >= s.Length) return YNode.S("", true);
            char c = s[p];
            if (c == '[') {
                p++;
                var seq = YNode.NewSeq(true);
                while (true) {
                    SkipWs(s, ref p);
                    if (p >= s.Length) throw new YamlError(lineNo, "brak ']'");
                    if (s[p] == ']') { p++; break; }
                    seq.Seq.Add(ParseFlow(s, ref p, lineNo, true));
                    SkipWs(s, ref p);
                    if (p < s.Length && s[p] == ',') p++;
                    else if (p < s.Length && s[p] != ']') throw new YamlError(lineNo, "oczekiwano ',' lub ']'");
                }
                return seq;
            }
            if (c == '{') {
                p++;
                var map = YNode.NewMap();
                map.Flow = true;
                while (true) {
                    SkipWs(s, ref p);
                    if (p >= s.Length) throw new YamlError(lineNo, "brak '}'");
                    if (s[p] == '}') { p++; break; }
                    var keyNode = ParseFlowScalar(s, ref p, lineNo, true);
                    SkipWs(s, ref p);
                    if (p >= s.Length || s[p] != ':') throw new YamlError(lineNo, "oczekiwano ':' w mapie {...}");
                    p++;
                    var val = ParseFlow(s, ref p, lineNo, true);
                    map.Set(keyNode.Text, val);
                    SkipWs(s, ref p);
                    if (p < s.Length && s[p] == ',') p++;
                    else if (p < s.Length && s[p] != '}') throw new YamlError(lineNo, "oczekiwano ',' lub '}'");
                }
                return map;
            }
            return ParseFlowScalar(s, ref p, lineNo, inFlow);
        }

        static YNode ParseFlowScalar(string s, ref int p, int lineNo, bool inFlow)
        {
            SkipWs(s, ref p);
            if (p < s.Length && (s[p] == '"' || s[p] == '\'')) {
                char q = s[p++];
                var sb = new StringBuilder();
                while (true) {
                    if (p >= s.Length) throw new YamlError(lineNo, "niezamknięty cudzysłów");
                    char c = s[p++];
                    if (q == '\'' && c == '\'') {
                        if (p < s.Length && s[p] == '\'') { sb.Append('\''); p++; continue; }
                        break;
                    }
                    if (q == '"' && c == '"') break;
                    if (q == '"' && c == '\\' && p < s.Length) {
                        char e = s[p++];
                        switch (e) {
                        case 'n': sb.Append('\n'); break;
                        case 't': sb.Append('\t'); break;
                        case 'r': sb.Append('\r'); break;
                        case '0': sb.Append('\0'); break;
                        default: sb.Append(e); break;
                        }
                        continue;
                    }
                    sb.Append(c);
                }
                return new YNode { Kind = YNode.K.Scalar, Text = sb.ToString(), Quoted = true };
            }
            int start = p;
            while (p < s.Length) {
                char c = s[p];
                if (inFlow && (c == ',' || c == ']' || c == '}')) break;
                if (inFlow && c == ':' && (p + 1 >= s.Length || s[p + 1] == ' ' || s[p + 1] == ',' || s[p + 1] == '}')) break;
                p++;
            }
            string plain = s.Substring(start, p - start).Trim();
            if (!inFlow && plain.Contains(": "))
                throw new YamlError(lineNo, "wartość \"" + plain + "\" zawiera \": \" – ujmij ją w cudzysłów (inaczej yaml-cpp odrzuci plik)");
            return new YNode { Kind = YNode.K.Scalar, Text = plain, Plain = true };
        }

        // ---------------- emitter ----------------
        static readonly Regex TypedLiteral = new Regex(@"^([-+]?(0x[0-9a-fA-F]+|0o[0-7]+|[0-9]+(\.[0-9]+)?([eE][-+]?[0-9]+)?|\.[0-9]+)|true|false|True|False|TRUE|FALSE)$");
        static readonly HashSet<string> Specials = new HashSet<string>(StringComparer.OrdinalIgnoreCase) { "true", "false", "yes", "no", "on", "off", "y", "n", "null", "~" };

        public static bool IsTypedLiteral(string t) { return TypedLiteral.IsMatch(t); }

        public static bool NeedsQuote(string s, bool inFlow)
        {
            if (s.Length == 0) return true;
            if (s != s.Trim()) return true;
            if ("!&*{}[],#|>@`\"'%".IndexOf(s[0]) >= 0) return true;
            if (s == "-" || s.StartsWith("- ") || s.StartsWith("? ") || s == "?" || s.StartsWith(": ")) return true;
            if (s.Contains(": ") || s.Contains(" #") || s.EndsWith(":")) return true;
            if (s.IndexOfAny(new[] { '\t', '\n', '\r' }) >= 0) return true;
            if (inFlow && s.IndexOfAny(new[] { ',', '[', ']', '{', '}' }) >= 0) return true;
            if (Specials.Contains(s)) return true;
            return false;
        }

        public static string QuoteString(string s)
        {
            bool needDouble = s.Any(c => c < ' ' && c != '\t') || s.Contains("\t");
            if (!needDouble) return "'" + s.Replace("'", "''") + "'";
            var sb = new StringBuilder("\"");
            foreach (char c in s) {
                switch (c) {
                case '\\': sb.Append("\\\\"); break;
                case '"': sb.Append("\\\""); break;
                case '\n': sb.Append("\\n"); break;
                case '\r': sb.Append("\\r"); break;
                case '\t': sb.Append("\\t"); break;
                default:
                    if (c < ' ') sb.Append("\\x").Append(((int)c).ToString("x2"));
                    else sb.Append(c);
                    break;
                }
            }
            return sb.Append('"').ToString();
        }

        public static string Scalar(YNode n, bool inFlow)
        {
            string t = n.Text ?? "";
            if (n.Plain && !n.Quoted) {
                if (t.Length == 0) return "";
                if (IsTypedLiteral(t)) return t;
                // An imported plain scalar (e.g. "!a28e145b", a tag): keep it as written.
                if (!inFlow || t.IndexOfAny(new[] { ',', ']', '}' }) < 0) return t;
            }
            return NeedsQuote(t, inFlow) ? QuoteString(t) : t;
        }

        public static string Key(string k)
        {
            return NeedsQuote(k, false) || k.Contains(":") ? QuoteString(k) : k;
        }

        public static string Inline(YNode n)
        {
            if (n.IsScalar) return Scalar(n, true);
            if (n.IsSeq) return "[" + string.Join(", ", n.Seq.Select(x => Inline(x))) + "]";
            return "{ " + string.Join(", ", n.Map.Select(kv => Key(kv.Key) + ": " + Inline(kv.Value))) + " }";
        }

        public static string Emit(YNode root, Func<string, string> help)
        {
            var sb = new StringBuilder();
            EmitMap(sb, root, 0, "", help, true);
            return sb.ToString();
        }

        static IEnumerable<string> Wrap(string text, int width)
        {
            var words = text.Split(' ');
            var line = new StringBuilder();
            foreach (var w in words) {
                if (line.Length > 0 && line.Length + 1 + w.Length > width) {
                    yield return line.ToString();
                    line.Clear();
                }
                if (line.Length > 0) line.Append(' ');
                line.Append(w);
            }
            if (line.Length > 0) yield return line.ToString();
        }

        static void EmitMap(StringBuilder sb, YNode map, int ind, string prefix, Func<string, string> help, bool top)
        {
            foreach (var kv in map.Map) {
                string path = prefix.Length == 0 ? kv.Key : prefix + "." + kv.Key;
                if (top && sb.Length > 0) sb.Append('\n');
                if (help != null) {
                    string h = help(path);
                    if (!string.IsNullOrEmpty(h))
                        foreach (var l in Wrap(h, 100 - ind))
                            sb.Append(' ', ind).Append("# ").Append(l).Append('\n');
                }
                EmitEntry(sb, Key(kv.Key), kv.Value, ind, path, help);
            }
        }

        static void EmitEntry(StringBuilder sb, string key, YNode v, int ind, string path, Func<string, string> help)
        {
            sb.Append(' ', ind).Append(key).Append(':');
            if (v.IsScalar) {
                string s = Scalar(v, false);
                if (s.Length > 0) sb.Append(' ').Append(s);
                sb.Append('\n');
            } else if (v.IsSeq) {
                if (v.Seq.Count == 0) { sb.Append(" []\n"); return; }
                if (v.Flow && v.Seq.All(x => !x.IsMap)) { sb.Append(' ').Append(Inline(v)).Append('\n'); return; }
                sb.Append('\n');
                EmitSeqItems(sb, v, ind + 2, path, help);
            } else {
                if (v.Map.Count == 0) { sb.Append(" {}\n"); return; }
                sb.Append('\n');
                EmitMap(sb, v, ind + 2, path, help, false);
            }
        }

        static void EmitSeqItems(StringBuilder sb, YNode seq, int ind, string path, Func<string, string> help)
        {
            foreach (var item in seq.Seq) {
                if (item.IsMap && item.Map.Count > 0) {
                    var tmp = new StringBuilder();
                    EmitMap(tmp, item, ind + 2, path, null, false);
                    string block = tmp.ToString();
                    sb.Append(' ', ind).Append("- ").Append(block.Substring(ind + 2));
                } else if (item.IsSeq) {
                    sb.Append(' ', ind).Append("- ").Append(Inline(item)).Append('\n');
                } else if (item.IsMap) {
                    sb.Append(' ', ind).Append("- {}\n");
                } else {
                    sb.Append(' ', ind).Append("- ").Append(Scalar(item, false)).Append('\n');
                }
            }
        }
    }

    // -------------------------------------------------------------------------------------
    // One row of the form: include checkbox + editor + help.
    // -------------------------------------------------------------------------------------
    class FieldEditor
    {
        public readonly Field F;
        public readonly CheckBox Include;
        public readonly Control Editor;
        public readonly Label Help;
        public event EventHandler Changed;

        TextBox txt;
        ComboBox cmb;
        TextBox pinNum, pinChip, pinLine;
        DataGridView grid;
        bool suppress;

        public FieldEditor(Field f, ToolTip tip)
        {
            F = f;
            Include = new CheckBox { Text = f.Path.Length > 2 ? f.Path[1] + "." + f.Key : f.FullKey, AutoSize = true, Margin = new Padding(3, 6, 8, 3) };
            Include.Font = new Font(Include.Font, FontStyle.Bold);
            Include.CheckedChanged += delegate { Fire(); };
            string plats = f.Plats == Plat.All ? "" : "  [" + PlatInfo.List(f.Plats) + "]";
            Help = new Label { Text = f.Help + plats, AutoSize = true, MaximumSize = new Size(330, 0), ForeColor = SystemColors.GrayText, Margin = new Padding(3, 6, 3, 8) };
            tip.SetToolTip(Include, f.Help);

            switch (f.Type) {
            case FT.Str:
            case FT.Int:
                txt = new TextBox { Width = 300, Text = f.Default };
                txt.TextChanged += OnEdit;
                Editor = txt;
                break;
            case FT.Bool:
                cmb = new ComboBox { Width = 120, DropDownStyle = ComboBoxStyle.DropDownList };
                cmb.Items.AddRange(new object[] { "true", "false" });
                cmb.SelectedItem = f.Default == "false" ? "false" : "true";
                cmb.SelectedIndexChanged += OnEdit;
                Editor = cmb;
                break;
            case FT.Combo:
                cmb = new ComboBox { Width = 300, DropDownStyle = ComboBoxStyle.DropDown };
                cmb.Items.AddRange(f.Options.Cast<object>().ToArray());
                cmb.Text = f.Default;
                cmb.TextChanged += OnEdit;
                cmb.SelectedIndexChanged += OnEdit;
                Editor = cmb;
                break;
            case FT.Pin: {
                var fl = new FlowLayoutPanel { AutoSize = true, WrapContents = false, Margin = new Padding(0) };
                pinNum = new TextBox { Width = 60 };
                pinChip = new TextBox { Width = 40 };
                pinLine = new TextBox { Width = 40 };
                fl.Controls.Add(new Label { Text = "pin", AutoSize = true, Margin = new Padding(3, 6, 0, 0) });
                fl.Controls.Add(pinNum);
                fl.Controls.Add(new Label { Text = "gpiochip", AutoSize = true, Margin = new Padding(8, 6, 0, 0) });
                fl.Controls.Add(pinChip);
                fl.Controls.Add(new Label { Text = "line", AutoSize = true, Margin = new Padding(8, 6, 0, 0) });
                fl.Controls.Add(pinLine);
                tip.SetToolTip(pinChip, "Opcjonalnie: numer /dev/gpiochipN dla tego pinu (domyślnie Lora.gpiochip).");
                tip.SetToolTip(pinLine, "Opcjonalnie: linia w gpiochipie (domyślnie = pin).");
                foreach (var t in new[] { pinNum, pinChip, pinLine }) t.TextChanged += OnEdit;
                Editor = fl;
                break;
            }
            case FT.List:
            case FT.KeyVal:
                txt = new TextBox { Width = 300, Height = 74, Multiline = true, ScrollBars = ScrollBars.Vertical, AcceptsReturn = true, WordWrap = false };
                txt.TextChanged += OnEdit;
                Editor = txt;
                break;
            case FT.RfSwitch:
                grid = NewGrid(470, 238);
                grid.AllowUserToAddRows = false;
                grid.Columns.Add(new DataGridViewTextBoxColumn { HeaderText = "wiersz", ReadOnly = true, Width = 96 });
                var opts = new[] { "", "DIO5", "DIO6", "DIO7", "DIO8", "DIO9", "DIO10", "DIO11", "LOW", "HIGH" };
                for (int c = 1; c <= 5; c++) {
                    var col = new DataGridViewComboBoxColumn { HeaderText = "pin " + c, Width = 64, FlatStyle = FlatStyle.Flat };
                    col.Items.AddRange(opts.Cast<object>().ToArray());
                    grid.Columns.Add(col);
                }
                ResetRfRows();
                Editor = grid;
                break;
            case FT.ButtonMap: {
                grid = NewGrid(430, 130);
                var a = new DataGridViewComboBoxColumn { HeaderText = "akcja", Width = 110, FlatStyle = FlatStyle.Flat };
                a.Items.AddRange(Schema.Actions.Cast<object>().ToArray());
                grid.Columns.Add(a);
                grid.Columns.Add(new DataGridViewTextBoxColumn { HeaderText = f.Key == "ArcadeBonnetButtons" ? "przyciski (1A, 1C...)" : "kody evdev (0x121, 0x123...)", Width = 270 });
                Editor = grid;
                break;
            }
            case FT.Sensors: {
                grid = NewGrid(470, 160);
                var tcol = new DataGridViewComboBoxColumn { HeaderText = "Type", Width = 150, FlatStyle = FlatStyle.Flat };
                tcol.Items.AddRange(Schema.SensorTypes.Cast<object>().ToArray());
                grid.Columns.Add(tcol);
                grid.Columns.Add(new DataGridViewTextBoxColumn { HeaderText = "Command", Width = 230 });
                grid.Columns.Add(new DataGridViewTextBoxColumn { HeaderText = "Scale", Width = 60 });
                Editor = grid;
                break;
            }
            }
            if (grid != null) {
                grid.CellValueChanged += delegate { OnEdit(null, null); };
                grid.RowsRemoved += delegate { OnEdit(null, null); };
                grid.CurrentCellDirtyStateChanged += delegate { if (grid.IsCurrentCellDirty) grid.CommitEdit(DataGridViewDataErrorContexts.Commit); };
                grid.DataError += (s, e) => { e.ThrowException = false; };
            }
            Editor.Margin = new Padding(3, 3, 8, 3);
        }

        static DataGridView NewGrid(int w, int h)
        {
            return new DataGridView {
                Width = w, Height = h, RowHeadersWidth = 24, AllowUserToResizeRows = false,
                ColumnHeadersHeightSizeMode = DataGridViewColumnHeadersHeightSizeMode.AutoSize,
                BackgroundColor = SystemColors.Window, EditMode = DataGridViewEditMode.EditOnEnter,
                SelectionMode = DataGridViewSelectionMode.CellSelect
            };
        }

        void ResetRfRows()
        {
            grid.Rows.Clear();
            grid.Rows.Add("pins");
            foreach (var m in Schema.RfModes) grid.Rows.Add(m);
        }

        void OnEdit(object s, EventArgs e)
        {
            if (suppress) return;
            if (!Include.Checked) {
                suppress = true;
                Include.Checked = true;
                suppress = false;
            }
            Fire();
        }

        void Fire()
        {
            if (suppress) return;
            var h = Changed;
            if (h != null) h(this, EventArgs.Empty);
        }

        public bool Active { get { return Include.Checked && Include.Enabled; } }

        public void SetEnabled(bool on)
        {
            Include.Enabled = on;
            Editor.Enabled = on;
            Help.Enabled = on;
        }

        // ---- reading ----
        public string Text
        {
            get {
                if (txt != null) return txt.Text.Trim();
                if (cmb != null) return cmb.Text.Trim();
                if (pinNum != null) return pinNum.Text.Trim();
                return "";
            }
        }

        public List<string> Lines
        {
            get {
                if (txt == null) return new List<string>();
                var sep = F.Flow ? new[] { '\n', '\r', ',' } : new[] { '\n', '\r' };
                return txt.Text.Split(sep, StringSplitOptions.RemoveEmptyEntries).Select(x => x.Trim()).Where(x => x.Length > 0).ToList();
            }
        }

        public string PinChip { get { return pinChip == null ? "" : pinChip.Text.Trim(); } }
        public string PinLine { get { return pinLine == null ? "" : pinLine.Text.Trim(); } }

        public List<string[]> GridRows
        {
            get {
                var rows = new List<string[]>();
                if (grid == null) return rows;
                foreach (DataGridViewRow r in grid.Rows) {
                    if (r.IsNewRow) continue;
                    var cells = new string[r.Cells.Count];
                    for (int c = 0; c < cells.Length; c++) cells[c] = r.Cells[c].Value == null ? "" : r.Cells[c].Value.ToString().Trim();
                    rows.Add(cells);
                }
                return rows;
            }
        }

        public static YNode Typed(string t)
        {
            return Yaml.IsTypedLiteral(t) ? YNode.S(t, true) : YNode.S(t, false);
        }

        static YNode PinNode(string pin, string chip, string line)
        {
            if (chip.Length == 0 && line.Length == 0) return Typed(pin);
            var m = YNode.NewMap();
            m.Set("pin", Typed(pin));
            if (chip.Length > 0) m.Set("gpiochip", Typed(chip));
            if (line.Length > 0) m.Set("line", Typed(line));
            return m;
        }

        public static string NodeNumToHex(string s)
        {
            if (s.StartsWith("!")) return "0x" + s.Substring(1);
            return s;
        }

        public YNode GetNode()
        {
            switch (F.Type) {
            case FT.Str:
                return YNode.S(txt.Text.Trim(), false);
            case FT.Int:
            case FT.Bool:
                return Typed(Text);
            case FT.Combo:
                return F.StringValue ? YNode.S(Text, false) : Typed(Text);
            case FT.Pin:
                if (Text.Length == 0) return null;
                return PinNode(Text, PinChip, PinLine);
            case FT.List: {
                var seq = YNode.NewSeq(F.Flow);
                foreach (var l in Lines) {
                    switch (F.Item) {
                    case ListItem.Pin: {
                        var p = l.Split(new[] { ',', ' ', ';' }, StringSplitOptions.RemoveEmptyEntries);
                        seq.Seq.Add(PinNode(p[0], p.Length > 1 ? p[1] : "", p.Length > 2 ? p[2] : ""));
                        break;
                    }
                    case ListItem.NodeNum:
                        seq.Seq.Add(Typed(NodeNumToHex(l)));
                        break;
                    case ListItem.Int:
                        seq.Seq.Add(Typed(l));
                        break;
                    default:
                        seq.Seq.Add(YNode.S(l, false));
                        break;
                    }
                }
                if (seq.Seq.Count == 0) return null;
                return seq;
            }
            case FT.KeyVal: {
                var map = YNode.NewMap();
                foreach (var l in Lines) {
                    int c = l.IndexOf(':');
                    if (c <= 0) continue;
                    string k = l.Substring(0, c).Trim();
                    string v = l.Substring(c + 1).Trim();
                    YNode val;
                    try { val = Yaml.ParseInline(v, 0); } catch (YamlError) { val = YNode.S(v, false); }
                    map.Set(k, val);
                }
                return map.Map.Count == 0 ? null : map;
            }
            case FT.RfSwitch: {
                var rows = GridRows;
                var map = YNode.NewMap();
                var pins = YNode.NewSeq(true);
                int n = 0;
                for (int c = 1; c <= 5; c++) {
                    if (rows[0][c].Length == 0) continue;
                    pins.Seq.Add(YNode.S(rows[0][c], true));
                    n = c;
                }
                if (pins.Seq.Count == 0) return null;
                map.Set("pins", pins);
                for (int r = 1; r < rows.Count; r++) {
                    if (rows[r].Skip(1).All(x => x.Length == 0)) continue;
                    var row = YNode.NewSeq(true);
                    for (int c = 1; c <= 5; c++) {
                        if (rows[0][c].Length == 0) continue;
                        row.Seq.Add(YNode.S(rows[r][c].Length == 0 ? "LOW" : rows[r][c], true));
                    }
                    map.Set(rows[r][0], row);
                }
                return map;
            }
            case FT.ButtonMap: {
                var map = YNode.NewMap();
                foreach (var r in GridRows) {
                    if (r[0].Length == 0 || r[1].Length == 0) continue;
                    var codes = r[1].Split(new[] { ',', ' ', ';' }, StringSplitOptions.RemoveEmptyEntries);
                    if (codes.Length == 1) map.Set(r[0], Typed(codes[0]));
                    else {
                        var s = YNode.NewSeq(true);
                        foreach (var c in codes) s.Seq.Add(Typed(c));
                        map.Set(r[0], s);
                    }
                }
                return map.Map.Count == 0 ? null : map;
            }
            case FT.Sensors: {
                var seq = YNode.NewSeq(false);
                foreach (var r in GridRows) {
                    if (r[0].Length == 0 && r[1].Length == 0) continue;
                    var m = YNode.NewMap();
                    m.Set("Type", YNode.S(r[0], false));
                    m.Set("Command", YNode.S(r[1], false));
                    if (r[2].Length > 0) m.Set("Scale", Typed(r[2]));
                    seq.Seq.Add(m);
                }
                return seq.Seq.Count == 0 ? null : seq;
            }
            }
            return null;
        }

        // ---- writing ----
        public void Reset()
        {
            suppress = true;
            Include.Checked = false;
            switch (F.Type) {
            case FT.Str:
            case FT.Int:
                txt.Text = F.Default;
                break;
            case FT.Bool:
                cmb.SelectedItem = F.Default == "false" ? "false" : "true";
                break;
            case FT.Combo:
                cmb.Text = F.Default;
                break;
            case FT.Pin:
                pinNum.Text = pinChip.Text = pinLine.Text = "";
                break;
            case FT.List:
            case FT.KeyVal:
                txt.Text = "";
                break;
            case FT.RfSwitch:
                ResetRfRows();
                break;
            default:
                grid.Rows.Clear();
                break;
            }
            suppress = false;
        }

        public void SetValue(string v)
        {
            suppress = true;
            if (txt != null) txt.Text = v;
            else if (cmb != null) {
                if (F.Type == FT.Bool) cmb.SelectedItem = v.ToLowerInvariant() == "false" ? "false" : "true";
                else cmb.Text = v;
            } else if (pinNum != null) { pinNum.Text = v; pinChip.Text = ""; pinLine.Text = ""; }
            Include.Checked = true;
            suppress = false;
        }

        static string PinText(YNode n)
        {
            if (n.IsMap) {
                var p = n.Get("pin");
                var c = n.Get("gpiochip");
                var l = n.Get("line");
                var parts = new List<string> { p == null ? "" : p.Text };
                if (c != null || l != null) parts.Add(c == null ? "" : c.Text);
                if (l != null) parts.Add(l.Text);
                return string.Join(",", parts);
            }
            return n.Text;
        }

        // Returns false when the node's shape does not fit this field (left for the raw YAML box).
        public bool SetNode(YNode n)
        {
            suppress = true;
            try {
                switch (F.Type) {
                case FT.Str:
                case FT.Int:
                case FT.Bool:
                case FT.Combo:
                    if (!n.IsScalar) return false;
                    suppress = false;
                    SetValue(n.Text);
                    return true;
                case FT.Pin:
                    if (n.IsScalar) { pinNum.Text = n.Text; pinChip.Text = ""; pinLine.Text = ""; }
                    else if (n.IsMap) {
                        var p = n.Get("pin");
                        var c = n.Get("gpiochip");
                        var l = n.Get("line");
                        pinNum.Text = p == null ? "" : p.Text;
                        pinChip.Text = c == null ? "" : c.Text;
                        pinLine.Text = l == null ? "" : l.Text;
                    } else return false;
                    break;
                case FT.List: {
                    var items = n.IsSeq ? n.Seq : new List<YNode> { n };
                    if (items.Any(x => x.IsSeq || (x.IsMap && F.Item != ListItem.Pin))) return false;
                    txt.Text = string.Join("\r\n", items.Select(x => F.Item == ListItem.Pin ? PinText(x) : x.Text));
                    break;
                }
                case FT.KeyVal:
                    if (!n.IsMap) return false;
                    txt.Text = string.Join("\r\n", n.Map.Select(kv => kv.Key + ": " + Yaml.Inline(kv.Value)));
                    break;
                case FT.RfSwitch: {
                    if (!n.IsMap) return false;
                    ResetRfRows();
                    var pins = n.Get("pins");
                    if (pins != null && pins.IsSeq)
                        for (int c = 0; c < Math.Min(5, pins.Seq.Count); c++) grid.Rows[0].Cells[c + 1].Value = pins.Seq[c].Text;
                    for (int r = 0; r < Schema.RfModes.Length; r++) {
                        var row = n.Get(Schema.RfModes[r]);
                        if (row == null || !row.IsSeq) continue;
                        for (int c = 0; c < Math.Min(5, row.Seq.Count); c++) grid.Rows[r + 1].Cells[c + 1].Value = row.Seq[c].Text;
                    }
                    break;
                }
                case FT.ButtonMap:
                    if (!n.IsMap) return false;
                    grid.Rows.Clear();
                    foreach (var kv in n.Map) {
                        string action = kv.Key.ToLowerInvariant();
                        string codes = kv.Value.IsSeq ? string.Join(", ", kv.Value.Seq.Select(x => x.Text)) : kv.Value.Text;
                        int idx = grid.Rows.Add();
                        if (Schema.Actions.Contains(action)) grid.Rows[idx].Cells[0].Value = action;
                        grid.Rows[idx].Cells[1].Value = codes;
                    }
                    break;
                case FT.Sensors:
                    if (!n.IsSeq || n.Seq.Any(x => !x.IsMap)) return false;
                    grid.Rows.Clear();
                    foreach (var e in n.Seq) {
                        var t = e.Get("Type");
                        var c = e.Get("Command");
                        var s = e.Get("Scale");
                        int idx = grid.Rows.Add();
                        string type = t == null ? "" : t.Text;
                        if (Schema.SensorTypes.Contains(type)) grid.Rows[idx].Cells[0].Value = type;
                        grid.Rows[idx].Cells[1].Value = c == null ? "" : c.Text;
                        grid.Rows[idx].Cells[2].Value = s == null ? "" : s.Text;
                    }
                    break;
                }
                Include.Checked = true;
                return true;
            } finally {
                suppress = false;
            }
        }
    }

    // -------------------------------------------------------------------------------------
    // Validation: what meshtasticd (and its --check) would complain about.
    // -------------------------------------------------------------------------------------
    enum Lvl { Error, Warn, Info }

    class Issue
    {
        public Lvl Level;
        public string Key;
        public string Text;
        public Issue(Lvl l, string key, string text) { Level = l; Key = key; Text = text; }
    }

    class Validator
    {
        readonly Dictionary<string, FieldEditor> ed;
        readonly Plat plat;
        readonly bool showUnsupported;
        public readonly List<Issue> Issues = new List<Issue>();

        public Validator(Dictionary<string, FieldEditor> editors, Plat platform, bool unsupported)
        {
            ed = editors;
            plat = platform;
            showUnsupported = unsupported;
        }

        bool On(string k) { return ed[k].Active && Supported(k); }
        bool Supported(string k) { return showUnsupported || (ed[k].F.Plats & plat) != 0; }
        string V(string k) { return On(k) ? ed[k].Text : null; }
        void E(string k, string t) { Issues.Add(new Issue(Lvl.Error, k, t)); }
        void W(string k, string t) { Issues.Add(new Issue(Lvl.Warn, k, t)); }
        void I(string k, string t) { Issues.Add(new Issue(Lvl.Info, k, t)); }

        static bool TryInt(string s, out long v)
        {
            v = 0;
            if (s == null) return false;
            s = s.Trim();
            bool neg = s.StartsWith("-");
            if (neg || s.StartsWith("+")) s = s.Substring(1);
            bool ok;
            if (s.StartsWith("0x") || s.StartsWith("0X")) ok = long.TryParse(s.Substring(2), NumberStyles.HexNumber, CultureInfo.InvariantCulture, out v);
            else if (s.Length > 1 && s.StartsWith("0") && s.All(char.IsDigit)) { try { v = Convert.ToInt64(s, 8); ok = true; } catch { ok = false; } }
            else ok = long.TryParse(s, NumberStyles.None, CultureInfo.InvariantCulture, out v);
            if (neg) v = -v;
            return ok && v >= int.MinValue && v <= int.MaxValue;
        }

        static bool TryFloat(string s, out double v)
        {
            return double.TryParse(s, NumberStyles.Float, CultureInfo.InvariantCulture, out v);
        }

        static bool IsBool(string s) { return Regex.IsMatch(s, "^(true|false|True|False|TRUE|FALSE|yes|no|on|off|y|n|Yes|No|On|Off|Y|N|YES|NO|ON|OFF)$"); }

        public static bool AdminKeyOk(string b64)
        {
            try { return Convert.FromBase64String(b64.Trim()).Length == 32; } catch { return false; }
        }

        public static bool NodeNumOk(string s)
        {
            s = s.Trim();
            long v;
            if (s.StartsWith("!")) return Regex.IsMatch(s, "^![0-9a-fA-F]{1,8}$") && Convert.ToUInt32(s.Substring(1), 16) != 0;
            if (s.StartsWith("0x") || s.StartsWith("0X")) return Regex.IsMatch(s, "^0[xX][0-9a-fA-F]{1,8}$") && Convert.ToUInt32(s.Substring(2), 16) != 0;
            return long.TryParse(s, out v) && v > 0 && v <= uint.MaxValue;
        }

        public void Run()
        {
            CheckTypes();
            CheckPlatform();
            CheckLora();
            CheckGeneral();
            CheckOther();
            CheckPins();
        }

        void CheckTypes()
        {
            foreach (var e in ed.Values) {
                if (!e.Active || !Supported(e.F.FullKey)) continue;
                string k = e.F.FullKey;
                string t = e.Text;
                long n;
                switch (e.F.Type) {
                case FT.Int:
                    if (!TryInt(t, out n)) W(k, k + ": \"" + t + "\" nie jest liczbą całkowitą – meshtasticd po cichu użyje wartości domyślnej.");
                    break;
                case FT.Pin:
                    if (t.Length == 0) break;
                    if (!TryInt(t, out n)) E(k, k + ": numer pinu \"" + t + "\" nie jest liczbą.");
                    if (e.PinChip.Length > 0 && !TryInt(e.PinChip, out n)) E(k, k + ": gpiochip \"" + e.PinChip + "\" nie jest liczbą.");
                    if (e.PinLine.Length > 0 && !TryInt(e.PinLine, out n)) E(k, k + ": line \"" + e.PinLine + "\" nie jest liczbą.");
                    break;
                case FT.List:
                    if (e.F.Item == ListItem.Pin)
                        foreach (var l in e.Lines)
                            if (!l.Split(new[] { ',', ' ', ';' }, StringSplitOptions.RemoveEmptyEntries).All(p => TryInt(p, out n)))
                                E(k, k + ": \"" + l + "\" – oczekiwano \"pin\" albo \"pin,gpiochip,line\".");
                    break;
                }
            }
        }

        void CheckPlatform()
        {
            foreach (var e in ed.Values) {
                if (!e.Active) continue;
                if ((e.F.Plats & plat) == 0 && showUnsupported)
                    W(e.F.FullKey, e.F.FullKey + " nie działa na platformie " + PlatInfo.Short(plat) + " (obsługiwane: " + PlatInfo.List(e.F.Plats) + ").");
            }
        }

        void CheckLora()
        {
            string module = V("Lora.Module");
            string spidev = V("Lora.spidev");
            bool realChip = module != null && module != "auto" && module != "sim" && module != "transparent";

            if (module == null)
                I("Lora.Module", "Brak Lora.Module: meshtasticd zostawi poprzednią wartość (z innego pliku) albo uruchomi symulację, gdy nie ma żadnego radia.");
            else if (!Schema.LoraModules.Contains(module)) {
                var hint = Schema.LoraModules.FirstOrDefault(m => string.Equals(m, module, StringComparison.OrdinalIgnoreCase));
                E("Lora.Module", "Lora.Module \"" + module + "\" jest nieznany – meshtasticd nie wystartuje." + (hint != null ? " Wielkość liter ma znaczenie: chodziło o \"" + hint + "\"?" : ""));
            }

            if (module == "transparent") {
                if (plat == Plat.Windows) E("Lora.Module", "Module: transparent nie jest dostępny w kompilacji Windows (brak HAS_TRANSPARENT_RADIO).");
                else if (V("Lora.TransparentDevice") == null || V("Lora.TransparentDevice").Length == 0)
                    E("Lora.TransparentDevice", "Module: transparent wymaga Lora.TransparentDevice (port szeregowy albo host:port).");
            } else if (V("Lora.TransparentDevice") != null)
                I("Lora.TransparentDevice", "Lora.TransparentDevice działa tylko z Module: transparent.");

            if (plat == Plat.Windows || plat == Plat.MacOS) {
                if (realChip && (spidev == null || spidev != "ch341"))
                    E("Lora.spidev", "Na " + PlatInfo.Short(plat) + " radio SPI jest dostępne tylko przez mostek USB CH341 – ustaw Lora.spidev: ch341 (domyślne spidev0.0 nie istnieje).");
                if (realChip && plat == Plat.Windows && spidev == "ch341")
                    I("Lora.spidev", "Windows: CH341 obsługiwany przez sterownik WCH CH341PAR (CH341DLLA64.DLL) – zainstaluj go, Zadig/WinUSB nie jest potrzebny.");
            } else if (spidev != null && spidev != "ch341" && !Regex.IsMatch(spidev, @"^(/dev/)?spidev[0-9]+\.[0-9]+$")) {
                I("Lora.spidev", "Lora.spidev \"" + spidev + "\" nie wygląda jak /dev/spidevX.Y – radio i tak spróbuje go otworzyć.");
            }
            bool ch341 = spidev == "ch341";
            if (!ch341 && (On("Lora.USB_VID") || On("Lora.USB_PID") || On("Lora.USB_Serialnum")) && module != "auto")
                I("Lora.USB_PID", "USB_VID / USB_PID / USB_Serialnum mają znaczenie tylko dla spidev: ch341 (lub autodetekcji).");

            string tcxo = V("Lora.DIO3_TCXO_VOLTAGE");
            double fv;
            if (tcxo != null && !IsBool(tcxo) && !TryFloat(tcxo, out fv))
                W("Lora.DIO3_TCXO_VOLTAGE", "DIO3_TCXO_VOLTAGE musi być liczbą (V) albo true/false.");
            if (V("Lora.TCXO_OPTIONAL") == "true") {
                if (module == "RF95" || module == "sx1280")
                    W("Lora.TCXO_OPTIONAL", "TCXO_OPTIONAL nic nie robi dla " + module + " (brak sondowania TCXO).");
                if (tcxo != null && (tcxo == "false" || tcxo == "0"))
                    W("Lora.TCXO_OPTIONAL", "TCXO_OPTIONAL: true przeczy DIO3_TCXO_VOLTAGE: " + tcxo + ".");
            }
            if (!realChip && module != null && (On("Lora.DIO2_AS_RF_SWITCH") || tcxo != null || On("Lora.CS")))
                I("Lora.Module", "Przy Module: " + module + " ustawienia pinów i DIO2/DIO3 są ignorowane.");

            long irq;
            foreach (var k in new[] { "Lora.IRQ_DIO_NUM", "Lora.LR2021_IRQ_DIO_NUM" }) {
                string v = V(k);
                if (v == null) continue;
                if (!TryInt(v, out irq) || irq < 5 || irq > 11)
                    E(k, k + " = " + v + " poza zakresem DIO5–DIO11 – zostanie zignorowane (przerwanie na DIO5).");
                if (module != null && module != "lr2021" && module != "auto")
                    I(k, k + " dotyczy tylko LR2021.");
            }
            if (On("Lora.IRQ_DIO_NUM") && On("Lora.LR2021_IRQ_DIO_NUM"))
                W("Lora.LR2021_IRQ_DIO_NUM", "LR2021_IRQ_DIO_NUM jest czytane tylko, gdy brak IRQ_DIO_NUM – ta linia nic nie zmienia.");

            if (On("Lora.TX_GAIN_LORA")) {
                var pts = ed["Lora.TX_GAIN_LORA"].Lines;
                if (pts.Count > 22) W("Lora.TX_GAIN_LORA", "TX_GAIN_LORA: " + pts.Count + " punktów, czytane są tylko pierwsze 22.");
                foreach (var p in pts) {
                    long g;
                    if (!TryInt(p, out g)) E("Lora.TX_GAIN_LORA", "TX_GAIN_LORA: \"" + p + "\" nie jest liczbą całkowitą – meshtasticd nie wystartuje.");
                    else if (g < 0 || g > 65535) E("Lora.TX_GAIN_LORA", "TX_GAIN_LORA: " + g + " poza zakresem 0–65535.");
                }
            }
            if (On("Lora.IgnoreRelayNodes"))
                foreach (var n in ed["Lora.IgnoreRelayNodes"].Lines)
                    if (!NodeNumOk(n)) E("Lora.IgnoreRelayNodes", "IgnoreRelayNodes: \"" + n + "\" nie jest numerem węzła (0xea618fb4, !a28e145b, dziesiętnie, ≠ 0) – meshtasticd nie wystartuje.");

            // RF switch table
            if (On("Lora.rfswitch_table")) {
                var rows = ed["Lora.rfswitch_table"].GridRows;
                var pins = rows[0].Skip(1).Where(x => x.Length > 0).ToList();
                bool lr11 = module == "lr1110" || module == "lr1120" || module == "lr1121";
                bool lr20 = module == "lr2021";
                if (pins.Count == 0) E("Lora.rfswitch_table", "rfswitch_table bez wiersza pins – żaden pin przełącznika nie będzie sterowany.");
                if (module != null && module != "auto" && !lr11 && !lr20)
                    W("Lora.rfswitch_table", "rfswitch_table jest używana tylko przez LR11x0 i LR2021 – dla " + module + " zostanie zignorowana.");
                foreach (var p in pins) {
                    if (!p.StartsWith("DIO")) E("Lora.rfswitch_table", "rfswitch_table.pins: \"" + p + "\" – oczekiwano DIO5..DIO11.");
                    else if (lr11 && !new[] { "DIO5", "DIO6", "DIO7", "DIO8", "DIO10" }.Contains(p))
                        E("Lora.rfswitch_table", "rfswitch_table.pins: " + p + " nie jest pinem przełącznika w LR11x0 (DIO5, 6, 7, 8, 10).");
                }
                if (pins.Distinct().Count() != pins.Count) E("Lora.rfswitch_table", "rfswitch_table.pins: powtórzony pin.");
                for (int r = 1; r < rows.Count; r++) {
                    var vals = rows[r].Skip(1).ToList();
                    if (vals.All(x => x.Length == 0)) continue;
                    for (int c = 0; c < 5; c++) {
                        if (rows[0][c + 1].Length == 0 && vals[c].Length > 0)
                            W("Lora.rfswitch_table", rows[r][0] + ": wartość w kolumnie " + (c + 1) + " bez pinu – pominięta.");
                        if (vals[c].Length > 0 && vals[c] != "HIGH" && vals[c] != "LOW")
                            E("Lora.rfswitch_table", rows[r][0] + ": \"" + vals[c] + "\" – dozwolone HIGH lub LOW.");
                    }
                    string mode = rows[r][0];
                    if (lr20 && (mode == "MODE_TX_HP" || mode == "MODE_GNSS" || mode == "MODE_WIFI"))
                        W("Lora.rfswitch_table", mode + " nie istnieje w LR2021 – wiersz zostanie zignorowany.");
                    if (lr11 && mode == "MODE_RX_HF")
                        W("Lora.rfswitch_table", "MODE_RX_HF nie istnieje w LR11x0 – wiersz zostanie zignorowany.");
                }
                string irqDio = V("Lora.IRQ_DIO_NUM") ?? V("Lora.LR2021_IRQ_DIO_NUM") ?? (lr20 ? "5" : null);
                if (irqDio != null && lr20 && pins.Contains("DIO" + irqDio))
                    E("Lora.IRQ_DIO_NUM", "DIO" + irqDio + " jest jednocześnie pinem przerwania LR2021 i pinem rfswitch_table – radio nic nie odbierze. Ustaw IRQ_DIO_NUM na inny DIO.");
            }
        }

        void CheckGeneral()
        {
            string mac = V("General.MACAddress");
            string src = V("General.MACAddressSource");
            if (!string.IsNullOrEmpty(mac) && !string.IsNullOrEmpty(src))
                E("General.MACAddressSource", "MACAddress i MACAddressSource jednocześnie – meshtasticd nie wystartuje. Zostaw jedno.");
            if (!string.IsNullOrEmpty(mac)) {
                string d = mac.Replace(":", "").Replace("-", "");
                if (d.Length != 12 || !Regex.IsMatch(d, "^[0-9a-fA-F]+$"))
                    E("General.MACAddress", "MACAddress \"" + mac + "\" nie ma 12 cyfr szesnastkowych – zostanie zignorowany.");
            }
            long v;
            string mn = V("General.MaxNodes");
            if (mn != null && TryInt(mn, out v) && (v < 1 || v > 16000))
                E("General.MaxNodes", "MaxNodes poza zakresem 1–16000.");
            string mq = V("General.MaxMessageQueue");
            if (mq != null && TryInt(mq, out v) && v < 1)
                W("General.MaxMessageQueue", "MaxMessageQueue powinno być dodatnie.");
            string api = V("General.APIPort");
            if (api != null && TryInt(api, out v) && (v < 1024 || v > 65535))
                W("General.APIPort", "APIPort " + v + " jest ignorowany (dozwolone 1024–65535) – zostanie 4403.");
            string cd = V("General.ConfigDirectory");
            if (!string.IsNullOrEmpty(cd) && plat != Plat.Linux && plat != Plat.OpenWrt)
                I("General.ConfigDirectory", "Utwórz katalog " + cd + " przed startem – jeśli go nie ma, meshtasticd kończy pracę.");
            string dd = V("General.DataDirectory");
            if (dd != null) {
                if (dd.Length == 0) W("General.DataDirectory", "DataDirectory puste – zostanie domyślny katalog $HOME/.portduino/default.");
                else {
                    string norm = dd.Replace('\\', '/');
                    bool abs = norm.StartsWith("/") || Regex.IsMatch(norm, "^[A-Za-z]:/");
                    if (!abs) W("General.DataDirectory", "DataDirectory \"" + dd + "\" jest względny – zależy od katalogu startowego (usługa zwykle startuje w /). Podaj pełną ścieżkę.");
                    bool ram = Regex.IsMatch(norm, "^/(tmp|run|dev/shm)(/|$)") || (plat == Plat.OpenWrt && Regex.IsMatch(norm, "^/var(/|$)"));
                    if (ram) W("General.DataDirectory", "DataDirectory \"" + dd + "\" jest w RAM" + (plat == Plat.OpenWrt ? " (na OpenWrt /var → /tmp)" : "") + " – ustawienia węzła i baza węzłów znikną po restarcie.");
                    if (plat == Plat.OpenWrt && !ram) I("General.DataDirectory", "OpenWrt: dopisz " + dd + " do /etc/sysupgrade.conf, żeby przetrwał aktualizację systemu.");
                }
                I("General.DataDirectory", "DataDirectory działa tylko w meshtasticd, który zna ten klucz (ten fork); starsze wersje zgłoszą nieznany klucz i użyją $HOME/.portduino/default. -d w linii poleceń ma pierwszeństwo.");
            } else if (plat == Plat.OpenWrt)
                W("General.DataDirectory", "OpenWrt: bez DataDirectory (lub -d) stan węzła ląduje zwykle w /var, czyli w RAM – po restarcie routera ustawienia znikają.");
            string ad = V("General.AvailableDirectory");
            if (!string.IsNullOrEmpty(ad) && !ad.EndsWith("/") && !ad.EndsWith("\\"))
                W("General.AvailableDirectory", "AvailableDirectory powinien kończyć się ukośnikiem – nazwa pliku jest doklejana bezpośrednio.");
            if (plat == Plat.Windows)
                foreach (var k in new[] { "General.ConfigDirectory", "General.AvailableDirectory", "Logging.JSONFile", "Logging.TraceFile" }) {
                    string p = V(k);
                    if (!string.IsNullOrEmpty(p) && p.StartsWith("/"))
                        W(k, k + ": ścieżka uniksowa \"" + p + "\" na Windows – użyj np. C:/ProgramData/Meshtastic/...");
                }
            else
                foreach (var k in new[] { "General.ConfigDirectory", "General.AvailableDirectory", "Logging.JSONFile", "Logging.TraceFile" }) {
                    string p = V(k);
                    if (!string.IsNullOrEmpty(p) && Regex.IsMatch(p, @"^[A-Za-z]:[\\/]"))
                        W(k, k + ": ścieżka Windows \"" + p + "\" na " + PlatInfo.Short(plat) + ".");
                }
        }

        void CheckOther()
        {
            long v;
            // Security
            if (On("Security.AdminKeys")) {
                var keys = ed["Security.AdminKeys"].Lines;
                if (keys.Count > 16) W("Security.AdminKeys", "AdminKeys: " + keys.Count + " kluczy, czytane jest pierwsze 16.");
                foreach (var k in keys)
                    if (!AdminKeyOk(k)) E("Security.AdminKeys", "AdminKeys: \"" + k + "\" nie jest 32-bajtowym kluczem base64 – meshtasticd nie wystartuje.");
            }
            if (V("Security.DMShell") == "true") {
                if (!On("Security.AdminKeys")) W("Security.DMShell", "DMShell włączony, ale brak AdminKeys w tym pliku – powłoki użyje tylko posiadacz klucza admina skonfigurowanego gdzie indziej.");
                else I("Security.DMShell", "DMShell: posiadacz klucza admina dostaje powłokę jako użytkownik meshtasticd.");
            }

            // GPS
            if (On("GPS.SerialPath") && On("GPS.GpsdHost")) W("GPS.GpsdHost", "Ustawiono SerialPath i GpsdHost – GpsdHost ma pierwszeństwo.");
            string gp = V("GPS.GpsdPort");
            if (gp != null && TryInt(gp, out v) && (v < 1 || v > 65535)) E("GPS.GpsdPort", "GpsdPort poza 1–65535 – cała konfiguracja GPS zostanie zignorowana.");
            if (plat == Plat.Windows && On("GPS.GpsdPort") && !On("GPS.GpsdHost")) I("GPS.GpsdPort", "GpsdPort bez GpsdHost nic nie robi.");

            // Logging
            if (On("Logging.JSONFileRotate") && !On("Logging.JSONFile")) I("Logging.JSONFileRotate", "JSONFileRotate bez JSONFile nic nie robi.");
            string lv = V("Logging.LogLevel");
            if (lv != null && !new[] { "trace", "debug", "info", "warn", "error" }.Contains(lv)) W("Logging.LogLevel", "LogLevel \"" + lv + "\" nieznany – zostanie info.");
            string jf = V("Logging.JSONFilter");
            if (jf != null && !TryInt(jf, out v) && !ed["Logging.JSONFilter"].F.Options.Contains(jf)) W("Logging.JSONFilter", "JSONFilter \"" + jf + "\" nieznany – filtr nie zadziała.");
            string ascii = V("Logging.AsciiLogs");
            if (ascii != null && !IsBool(ascii)) E("Logging.AsciiLogs", "AsciiLogs musi być true/false – inaczej meshtasticd nie wystartuje.");

            // Webserver
            if (On("Webserver.HTTPPort") && !On("Webserver.Port")) W("Webserver.HTTPPort", "HTTPPort wymaga Webserver.Port.");
            if (V("Webserver.HTTPBindAll") == "true") W("Webserver.HTTPBindAll", "HTTPBindAll: true wystawia nieszyfrowane HTTP na wszystkich interfejsach.");
            foreach (var k in new[] { "Webserver.Port", "Webserver.HTTPPort" }) {
                string p = V(k);
                if (p != null && TryInt(p, out v) && (v < 1 || v > 65535)) E(k, k + " poza zakresem 1–65535.");
            }

            // Bluetooth
            string ad = V("Bluetooth.AdapterId");
            if (ad != null && !Regex.IsMatch(ad, "^hci[0-9]+$")) W("Bluetooth.AdapterId", "AdapterId \"" + ad + "\" – musi mieć postać hci0, hci1...; inaczej BLE się nie uruchomi.");

            // HostMetrics
            string ch = V("HostMetrics.Channel");
            if (ch != null && TryInt(ch, out v) && (v < 0 || v > 7)) W("HostMetrics.Channel", "Channel poza 0–7.");

            // Display
            string panel = V("Display.Panel");
            if (panel != null) {
                if (!Schema.Panels.Contains(panel)) W("Display.Panel", "Panel \"" + panel + "\" nieznany – ekran nie zostanie użyty (wielkość liter ma znaczenie).");
                bool spiPanel = panel != "X11" && panel != "FB" && panel != "HUB75";
                if (panel == "HUB75" && plat != Plat.Linux) E("Display.Panel", "HUB75 działa tylko na Raspberry Pi (Linux) z biblioteką rpi-rgb-led-matrix.");
                if (panel == "HUB75" && plat == Plat.Linux && !ed.Values.Any(e => e.F.Page == Schema.P_HUB && On(e.F.FullKey)))
                    I("Display.Panel", "HUB75 bez sekcji HUB75 – użyte zostaną wartości domyślne (64×64, regular).");
                if (spiPanel && (plat == Plat.Windows || plat == Plat.MacOS)) E("Display.Panel", "Panele SPI (" + panel + ") wymagają Linuksa ze spidev/GPIO.");
                if (panel == "FB" && plat != Plat.Linux && plat != Plat.OpenWrt) E("Display.Panel", "FB (framebuffer) tylko na Linuksie.");
                if (panel == "X11" && plat == Plat.OpenWrt) W("Display.Panel", "X11 na OpenWrt zwykle niedostępne.");
                if (panel == "X11" && (plat == Plat.Windows || plat == Plat.MacOS)) I("Display.Panel", "Okno ekranu wymaga kompilacji z GUI (Windows: native-windows-tft / native-windows-mui).");
                if (spiPanel && (!On("Display.Width") || !On("Display.Height"))) W("Display.Width", "Panel SPI bez Width/Height – ekran nie zostanie zainicjalizowany.");
                if (spiPanel && !On("Display.DC")) W("Display.DC", "Panel SPI zwykle wymaga pinu DC.");
            } else if (ed.Values.Any(e => e.Active && e.F.Section == "Display")) {
                I("Display.Panel", "Ustawienia Display bez Panel – bez panelu nie mają efektu (chyba że Panel jest w innym pliku).");
            }
            string ts = V("Touchscreen.Module");
            if (ts != null && !new[] { "XPT2046", "STMPE610", "GT911", "FT5x06" }.Contains(ts)) W("Touchscreen.Module", "Touchscreen.Module \"" + ts + "\" nieznany.");
            if ((ts == "GT911" || ts == "FT5x06") && !On("Touchscreen.I2CAddr")) I("Touchscreen.I2CAddr", ts + " to kontroler I2C – podaj I2CAddr (np. 0x38 / 0x5D).");
            if ((ts == "XPT2046" || ts == "STMPE610") && !On("Touchscreen.I2CAddr") && !On("Touchscreen.CS")) W("Touchscreen.CS", "Dotyk SPI wymaga pinu CS.");
            if (ts != null && !On("Touchscreen.IRQ")) I("Touchscreen.IRQ", "Dotyk zwykle potrzebuje pinu IRQ.");

            foreach (var k in new[] { "Display.spidev", "Touchscreen.spidev", "MAX31865.spidev" }) {
                string s = V(k);
                if (s != null && !Regex.IsMatch(s, @"^(/dev/)?spidev[0-9]\.[0-7]$")) E(k, k + " \"" + s + "\" – oczekiwano spidevX.Y (bus 0–9, device 0–7).");
            }
            var buses = new Dictionary<string, string>();
            foreach (var k in new[] { "Lora.spidev", "MAX31865.spidev" }) {
                string s = V(k);
                if (s == null || s == "ch341") continue;
                s = s.Replace("/dev/", "");
                if (buses.ContainsKey(s)) E(k, k + " " + s + " jest już używane przez " + buses[s] + " – dwa układy nie mogą dzielić jednego CS.");
                else buses[s] = k;
            }

            // Input
            string ab = V("Input.ArcadeBonnet");
            if (ab != null && TryInt(ab, out v)) {
                if (v != 0 && (v < 0x20 || v > 0x27)) E("Input.ArcadeBonnet", "ArcadeBonnet: adres poza 0x20–0x27.");
                if (v != 0 && !On("I2C.I2CDevice")) W("Input.ArcadeBonnet", "Arcade Bonnet wymaga I2C.I2CDevice.");
            }
            foreach (var k in new[] { "Input.JoystickButtons", "Input.ArcadeBonnetButtons" }) {
                if (!On(k)) continue;
                var owner = new Dictionary<string, string>();
                foreach (var r in ed[k].GridRows) {
                    if (r[0].Length == 0 && r[1].Length == 0) continue;
                    if (!Schema.Actions.Contains(r[0].ToLowerInvariant())) { W(k, k + ": akcja \"" + r[0] + "\" nieznana – przyciski nic nie zrobią."); continue; }
                    foreach (var c in r[1].Split(new[] { ',', ' ', ';' }, StringSplitOptions.RemoveEmptyEntries)) {
                        bool ok = k.EndsWith("ArcadeBonnetButtons") ? Regex.IsMatch(c, "^1[A-Fa-f]$") : (TryInt(c, out v) && v != 0);
                        if (!ok) W(k, k + "." + r[0] + ": \"" + c + "\" nie jest " + (k.EndsWith("ArcadeBonnetButtons") ? "przyciskiem 1A–1F." : "kodem evdev."));
                        string key = c.ToUpperInvariant();
                        if (owner.ContainsKey(key) && owner[key] != r[0]) W(k, k + ": przycisk " + c + " przypisany do \"" + owner[key] + "\" i \"" + r[0] + "\" – działa tylko ostatnie.");
                        owner[key] = r[0];
                    }
                }
            }
            string dir = V("Input.TrackballDirection");
            if (dir != null && dir != "RISING" && dir != "FALLING") W("Input.TrackballDirection", "TrackballDirection: tylko RISING lub FALLING.");

            // Sensors
            if (On("Sensors"))
                foreach (var r in ed["Sensors"].GridRows) {
                    if (r[0].Length == 0 && r[1].Length == 0) continue;
                    if (!Schema.SensorTypes.Contains(r[0])) E("Sensors", "Sensors: Type \"" + r[0] + "\" nieznany – meshtasticd nie wystartuje.");
                    if (r[1].Length == 0) E("Sensors", "Sensors: wpis " + r[0] + " bez Command – meshtasticd nie wystartuje.");
                    double sc;
                    if (r[2].Length > 0 && !TryFloat(r[2], out sc)) W("Sensors", "Sensors: Scale \"" + r[2] + "\" nie jest liczbą – zostanie 1.");
                }
            if (On("MAX31865.Wires") || On("MAX31865.DRDY")) {
                if (!On("MAX31865.spidev")) E("MAX31865.spidev", "MAX31865 bez spidev – meshtasticd nie dotrze do układu.");
            }
            string wires = V("MAX31865.Wires");
            if (wires != null && TryInt(wires, out v) && (v < 2 || v > 4)) E("MAX31865.Wires", "MAX31865.Wires musi być 2–4.");

            // WisBlock
            if (ed.Values.Any(e => e.Active && e.F.Section == "WisBlock") && (!On("WisBlock.Host") || !On("WisBlock.Carrier")))
                W("WisBlock.Host", "Sekcja WisBlock wymaga Host i Carrier.");
        }

        void CheckPins()
        {
            string spidev = V("Lora.spidev");
            bool ch341 = spidev == "ch341";
            long defChip = 0;
            string gc = V("Lora.gpiochip");
            if (gc != null) TryInt(gc, out defChip);
            var used = new Dictionary<string, string>();
            Action<string, string, string, string> claim = (owner, pin, chip, line) => {
                long p, c, l;
                if (!TryInt(pin, out p) || p < 0) return;
                if (chip.Length == 0 || !TryInt(chip, out c)) c = defChip;
                if (line.Length == 0 || !TryInt(line, out l)) l = p;
                string key = c + "/" + l;
                if (used.ContainsKey(key) && used[key] != owner)
                    W(owner, "Pin " + pin + " (gpiochip" + c + " line " + l + ") używany przez " + used[key] + " i " + owner + ".");
                else used[key] = owner;
            };
            foreach (var e in ed.Values) {
                if (!e.Active || !Supported(e.F.FullKey)) continue;
                if (ch341 && e.F.Section == "Lora") continue;   // CH341 pins live on the USB bridge, not the host
                if (e.F.Type == FT.Pin && e.Text.Length > 0) claim(e.F.FullKey, e.Text, e.PinChip, e.PinLine);
                if (e.F.Type == FT.List && e.F.Item == ListItem.Pin)
                    foreach (var l in e.Lines) {
                        var p = l.Split(new[] { ',', ' ', ';' }, StringSplitOptions.RemoveEmptyEntries);
                        claim(e.F.FullKey, p[0], p.Length > 1 ? p[1] : "", p.Length > 2 ? p[2] : "");
                    }
            }
        }
    }

    // -------------------------------------------------------------------------------------
    // Built-in presets (from bin/config.d) and per-platform defaults.
    // -------------------------------------------------------------------------------------
    static class Presets
    {
        public static readonly List<KeyValuePair<string, string>> BuiltIn = new List<KeyValuePair<string, string>> {
            P("LoRa: autodetekcja (Module: auto)", "Lora:\n  Module: auto\n"),
            P("LoRa: symulacja (Module: sim)", "Lora:\n  Module: sim\n"),
            P("USB CH341: MeshToad / MeshStick E22 (sx1262)",
              "Lora:\n  Module: sx1262\n  CS: 0\n  IRQ: 6\n  Reset: 2\n  Busy: 4\n  RXen: 1\n  DIO2_AS_RF_SWITCH: true\n  DIO3_TCXO_VOLTAGE: true\n  spidev: ch341\n  USB_PID: 0x5512\n  USB_VID: 0x1A86\n"),
            P("USB CH341: uMesh 1262 30 dBm",
              "Lora:\n  Module: sx1262\n  CS: 0\n  IRQ: 6\n  Reset: 1\n  Busy: 4\n  RXen: 2\n  DIO2_AS_RF_SWITCH: true\n  spidev: ch341\n  USB_PID: 0x5512\n  USB_VID: 0x1A86\n  DIO3_TCXO_VOLTAGE: true\n  SX126X_MAX_POWER: 22\n  TX_GAIN_LORA: [12, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 10, 10, 9, 8, 8, 7]\n"),
            P("USB CH341: Pinedio USB (sx1262)", "Lora:\n  Module: sx1262\n  CS: 0\n  IRQ: 10\n  spidev: ch341\n"),
            P("Transparent: inny węzeł przez TCP", "Lora:\n  Module: transparent\n  TransparentDevice: 192.168.1.50:4403\n"),
            P("Transparent: inny węzeł przez USB", "Lora:\n  Module: transparent\n  TransparentDevice: /dev/ttyACM0\n"),
            P("Raspberry Pi: Waveshare SX126x HAT", "Lora:\n  Module: sx1262\n  DIO2_AS_RF_SWITCH: true\n  CS: 21\n  IRQ: 16\n  Busy: 20\n  Reset: 18\n  SX126X_ANT_SW: 6\n"),
            P("Raspberry Pi: MeshAdv-Pi E22-900M30S", "Lora:\n  Module: sx1262\n  CS: 21\n  IRQ: 16\n  Busy: 20\n  Reset: 18\n  TXen: 13\n  RXen: 12\n  DIO3_TCXO_VOLTAGE: true\n"),
            P("Raspberry Pi: Adafruit RFM9x (RF95)", "Lora:\n  Module: RF95\n  Reset: 25\n  CS: 7\n  IRQ: 22\n"),
            P("Raspberry Pi 5: E22 sx1262 (gpiochip 4)", "Lora:\n  Module: sx1262\n  gpiochip: 4\n  CS: 21\n  IRQ: 16\n  Busy: 20\n  Reset: 18\n  DIO2_AS_RF_SWITCH: true\n  DIO3_TCXO_VOLTAGE: true\n"),
            P("OpenWrt One: mikroBUS sx1262", "Lora:\n  Module: sx1262\n  IRQ: 10\n  Busy: 12\n  spidev: spidev2.0\n  DIO2_AS_RF_SWITCH: true\n  DIO3_TCXO_VOLTAGE: true\n"),
            P("Luckfox Femtofox: SX1262 TCXO", "Lora:\n  Module: sx1262\n  gpiochip: 1\n  DIO2_AS_RF_SWITCH: true\n  DIO3_TCXO_VOLTAGE: true\n  CS: 16\n  IRQ: 23\n  Busy: 22\n  Reset: 25\n  RXen: 24\n  spidev: spidev0.0\n  spiSpeed: 2000000\n"),
            P("Ekran: Waveshare 2.8\" LCD HAT + dotyk", "Display:\n  Panel: ST7789\n  CS: 8\n  DC: 22\n  Backlight: 18\n  Width: 240\n  Height: 320\n  Reset: 27\n  Rotate: true\n  Invert: true\nTouchscreen:\n  Module: XPT2046\n  CS: 7\n  IRQ: 17\n"),
            P("Ekran: Adafruit PiTFT 2.8 + dotyk FT5x06", "Display:\n  Panel: ILI9341\n  CS: 8\n  DC: 25\n  Width: 240\n  Height: 320\n  Rotate: true\nTouchscreen:\n  Module: FT5x06\n  IRQ: 24\n  I2CAddr: 0x38\nI2C:\n  I2CDevice: /dev/i2c-1\n"),
            P("Ekran: okno X11/SDL 480×480 (MUI)", "Display:\n  Panel: X11\n  Width: 480\n  Height: 480\n  OffsetRotate: 0\nConfig:\n  DisplayMode: COLOR\n"),
            P("Ekran: matryca HUB75 64×64 (Adafruit HAT)", "Display:\n  Panel: HUB75\n  HUB75:\n    HardwareMapping: adafruit-hat-pwm\n    Rows: 64\n    Cols: 64\n    Brightness: 80\n    GPIOSlowdown: 4\n"),
            P("Usługa: serwer www (9443)", "Webserver:\n  Port: 9443\n  RootPath: /usr/share/meshtasticd/web\n"),
            P("Usługa: GPS przez gpsd", "GPS:\n  GpsdHost: localhost\n  GpsdPort: 2947\n"),
        };

        static KeyValuePair<string, string> P(string a, string b) { return new KeyValuePair<string, string>(a, b); }

        // Keys a fresh config for the platform starts with (the rest stays unticked).
        public static string PlatformDefaults(Plat p)
        {
            switch (p) {
            case Plat.Windows:
                return "Lora:\n  Module: auto\n  spidev: ch341\n" +
                       "Logging:\n  LogLevel: info\n" +
                       "General:\n  MaxNodes: 200\n  MaxMessageQueue: 100\n  AvailableDirectory: C:/ProgramData/Meshtastic/available.d/\n";
            case Plat.MacOS:
                return "Lora:\n  Module: auto\n  spidev: ch341\n" +
                       "Logging:\n  LogLevel: info\n" +
                       "General:\n  MaxNodes: 200\n  MaxMessageQueue: 100\n";
            case Plat.OpenWrt:
                return "Lora:\n  Module: auto\n" +
                       "Logging:\n  LogLevel: info\n" +
                       "General:\n  MaxNodes: 200\n  MaxMessageQueue: 100\n  ConfigDirectory: /etc/meshtasticd/config.d/\n  AvailableDirectory: /etc/meshtasticd/available.d/\n" +
                       "  DataDirectory: /etc/meshtasticd/data\n";
            default:
                return "Lora:\n  Module: auto\n" +
                       "Logging:\n  LogLevel: info\n" +
                       "Webserver:\n  Port: 9443\n  RootPath: /usr/share/meshtasticd/web\n" +
                       "General:\n  MaxNodes: 200\n  MaxMessageQueue: 100\n  ConfigDirectory: /etc/meshtasticd/config.d/\n  AvailableDirectory: /etc/meshtasticd/available.d/\n";
            }
        }

        // Editor defaults that differ per platform (paths), applied without ticking anything.
        public static Dictionary<string, string> PathHints(Plat p)
        {
            var d = new Dictionary<string, string>();
            if (p == Plat.Windows) {
                d["General.ConfigDirectory"] = "C:/ProgramData/Meshtastic/config.d/";
                d["General.AvailableDirectory"] = "C:/ProgramData/Meshtastic/available.d/";
                d["General.DataDirectory"] = "C:/ProgramData/Meshtastic/data";
                d["Logging.JSONFile"] = "C:/ProgramData/Meshtastic/packets.json";
                d["Logging.TraceFile"] = "C:/ProgramData/Meshtastic/trace.json";
                d["Lora.spidev"] = "ch341";
                d["HostMetrics.UserStringCommand"] = "hostname";
            } else if (p == Plat.MacOS) {
                d["General.ConfigDirectory"] = "/usr/local/etc/meshtasticd/config.d/";
                d["General.AvailableDirectory"] = "/usr/local/etc/meshtasticd/available.d/";
                d["General.DataDirectory"] = "/usr/local/var/meshtasticd";
                d["Logging.JSONFile"] = "/tmp/meshtasticd-packets.json";
                d["Logging.TraceFile"] = "/tmp/meshtasticd-trace.json";
                d["Lora.spidev"] = "ch341";
                d["GPS.SerialPath"] = "/dev/cu.usbmodem1101";
                d["HostMetrics.UserStringCommand"] = "hostname";
                d["Webserver.RootPath"] = "/usr/local/share/meshtasticd/web";
                d["Webserver.SSLKey"] = "/usr/local/etc/meshtasticd/ssl/private_key.pem";
                d["Webserver.SSLCert"] = "/usr/local/etc/meshtasticd/ssl/certificate.pem";
            } else {
                d["General.ConfigDirectory"] = "/etc/meshtasticd/config.d/";
                d["General.AvailableDirectory"] = "/etc/meshtasticd/available.d/";
                d["General.DataDirectory"] = p == Plat.OpenWrt ? "/etc/meshtasticd/data" : "/var/lib/meshtasticd/.portduino/default";
                d["Logging.JSONFile"] = "/var/log/meshtasticd-packets.json";
                d["Logging.TraceFile"] = "/var/log/meshtasticd.json";
                d["Lora.spidev"] = p == Plat.OpenWrt ? "spidev2.0" : "spidev0.0";
                d["GPS.SerialPath"] = p == Plat.OpenWrt ? "/dev/ttyS1" : "/dev/ttyS0";
                d["HostMetrics.UserStringCommand"] = p == Plat.OpenWrt ? "cat /tmp/sysinfo/model" : "cat /sys/firmware/devicetree/base/serial-number";
                d["Webserver.RootPath"] = "/usr/share/meshtasticd/web";
                d["Webserver.SSLKey"] = "/etc/meshtasticd/ssl/private_key.pem";
                d["Webserver.SSLCert"] = "/etc/meshtasticd/ssl/certificate.pem";
                d["General.MACAddressSource"] = p == Plat.OpenWrt ? "br-lan" : "eth0";
            }
            return d;
        }

        public static string Install(Plat p, string fileName)
        {
            var sb = new StringBuilder();
            switch (p) {
            case Plat.Linux:
                sb.AppendLine("LINUX (pakiet .deb/.rpm, Raspberry Pi OS, Armbian)");
                sb.AppendLine();
                sb.AppendLine("Główny plik:     /etc/meshtasticd/config.yaml");
                sb.AppendLine("Fragmenty:       /etc/meshtasticd/config.d/*.yaml   (nakładane po głównym, w kolejności katalogu)");
                sb.AppendLine("Gotowe sprzęty:  /etc/meshtasticd/available.d/     (skopiuj/podlinkuj do config.d)");
                sb.AppendLine();
                sb.AppendLine("Kopiowanie z Windows (PowerShell):");
                sb.AppendLine("  scp " + fileName + " pi@raspberrypi.local:/tmp/config.yaml");
                sb.AppendLine("Na hoście:");
                sb.AppendLine("  sudo cp /tmp/config.yaml /etc/meshtasticd/config.yaml");
                sb.AppendLine("  sudo meshtasticd --check                 # raport błędów konfiguracji");
                sb.AppendLine("  sudo systemctl restart meshtasticd");
                sb.AppendLine("  journalctl -u meshtasticd -f");
                sb.AppendLine();
                sb.AppendLine("SPI/I2C na Raspberry Pi: włącz w raspi-config (Interface Options) albo dtparam=spi=on / dtparam=i2c_arm=on w /boot/firmware/config.txt.");
                sb.AppendLine("Raspberry Pi 5: piny nagłówka są na gpiochip4 (Lora.gpiochip: 4).");
                break;
            case Plat.OpenWrt:
                sb.AppendLine("OPENWRT (pakiet meshtasticd, procd)");
                sb.AppendLine();
                sb.AppendLine("Główny plik:     /etc/meshtasticd/config.yaml");
                sb.AppendLine("Fragmenty:       /etc/meshtasticd/config.d/*.yaml");
                sb.AppendLine();
                sb.AppendLine("Kopiowanie z Windows (PowerShell; OpenWrt nie ma sftp – stąd -O):");
                sb.AppendLine("  scp -O " + fileName + " root@192.168.1.1:/etc/meshtasticd/config.yaml");
                sb.AppendLine("Na routerze:");
                sb.AppendLine("  meshtasticd --check");
                sb.AppendLine("  /etc/init.d/meshtasticd restart");
                sb.AppendLine("  logread -f -e meshtasticd");
                sb.AppendLine();
                sb.AppendLine("Stan węzła: /var to na OpenWrt /tmp (RAM). Ustaw General.DataDirectory: /etc/meshtasticd/data");
                sb.AppendLine("(albo -d w /etc/init.d/meshtasticd) i dopisz ten katalog do /etc/sysupgrade.conf:");
                sb.AppendLine("  echo /etc/meshtasticd/ >> /etc/sysupgrade.conf");
                sb.AppendLine("Mało RAM? Zmniejsz General.MaxNodes. Interfejs dla MACAddressSource to zwykle br-lan lub eth0.");
                sb.AppendLine("Pliku /etc/meshtasticd nie nadpisze sysupgrade, jeśli jest w /etc/sysupgrade.conf.");
                break;
            case Plat.MacOS:
                sb.AppendLine("MACOS (kompilacja native-macos, radio przez USB CH341 lub symulacja)");
                sb.AppendLine();
                sb.AppendLine("meshtasticd szuka ./config.yaml (bieżący katalog), potem /etc/meshtasticd/config.yaml; najprościej podać -c:");
                sb.AppendLine("  mkdir -p ~/meshtasticd && cp " + fileName + " ~/meshtasticd/config.yaml");
                sb.AppendLine("  meshtasticd --check -c ~/meshtasticd/config.yaml");
                sb.AppendLine("  meshtasticd -c ~/meshtasticd/config.yaml -d ~/meshtasticd/data");
                sb.AppendLine();
                sb.AppendLine("Brak BlueZ, GPIO i I2C: Bluetooth, piny hosta, ekrany SPI i dotyk nie działają.");
                sb.AppendLine("ID węzła: MAC interfejsu en0, chyba że ustawisz General.MACAddress.");
                sb.AppendLine("Serwer www tylko, gdy kompilowano z ulfius (brew install ulfius).");
                break;
            case Plat.Windows:
                sb.AppendLine("WINDOWS (instalator MSI / winget – usługa \"meshtasticd\")");
                sb.AppendLine();
                sb.AppendLine("Plik konfiguracji usługi:  C:\\ProgramData\\Meshtastic\\config.yaml");
                sb.AppendLine("Dane węzła:                C:\\ProgramData\\Meshtastic\\data");
                sb.AppendLine("Program:                   C:\\Program Files\\Meshtastic\\meshtasticd.exe");
                sb.AppendLine();
                sb.AppendLine("PowerShell (jako administrator):");
                sb.AppendLine("  Copy-Item " + fileName + " C:\\ProgramData\\Meshtastic\\config.yaml");
                sb.AppendLine("  & \"C:\\Program Files\\Meshtastic\\meshtasticd.exe\" --check -c C:\\ProgramData\\Meshtastic\\config.yaml");
                sb.AppendLine("  Restart-Service meshtasticd");
                sb.AppendLine();
                sb.AppendLine("Ręczne uruchomienie (bez usługi):");
                sb.AppendLine("  & \"C:\\Program Files\\Meshtastic\\meshtasticd.exe\" -c .\\config.yaml -d .\\data");
                sb.AppendLine();
                sb.AppendLine("Radio: tylko USB CH341 (spidev: ch341) – potrzebny sterownik WCH CH341PAR (CH341DLLA64.DLL).");
                sb.AppendLine("Niedostępne: Module: transparent, GPS przez port COM (użyj gpsd), Serial Module, Bluetooth, I2C, ekrany SPI.");
                sb.AppendLine("Okno ekranu (Panel: X11) tylko w kompilacjach native-windows-tft / native-windows-mui.");
                sb.AppendLine("ConfigDirectory: katalog musi istnieć (np. New-Item -ItemType Directory C:\\ProgramData\\Meshtastic\\config.d).");
                break;
            }
            sb.AppendLine();
            sb.AppendLine("Kilka plików: meshtasticd czyta główny config.yaml, a potem każdy *.yaml z General.ConfigDirectory.");
            sb.AppendLine("Większość kluczy z późniejszego pliku nadpisuje wcześniejsze; Security.AdminKeys i Sensors są dopisywane.");
            sb.AppendLine("W jednym pliku każdy klucz może wystąpić tylko raz – yaml-cpp bierze PIERWSZE wystąpienie.");
            return sb.ToString();
        }
    }

    // -------------------------------------------------------------------------------------
    // Main window.
    // -------------------------------------------------------------------------------------
    class MainForm : Form
    {
        readonly Dictionary<string, FieldEditor> editors = new Dictionary<string, FieldEditor>();
        readonly List<FieldEditor> editorList = new List<FieldEditor>();
        readonly ToolTip tip = new ToolTip { AutoPopDelay = 20000 };
        readonly ComboBox cmbPlatform = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList, Width = 330 };
        readonly ComboBox cmbPreset = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList, Width = 360 };
        readonly CheckBox chkComments = new CheckBox { Text = "Komentarze w pliku", AutoSize = true, Checked = true };
        readonly CheckBox chkUnsupported = new CheckBox { Text = "Pokaż opcje nieobsługiwane na tej platformie", AutoSize = true };
        readonly TextBox txtRaw = new TextBox { Multiline = true, ScrollBars = ScrollBars.Both, WordWrap = false, AcceptsReturn = true, AcceptsTab = false, Dock = DockStyle.Fill };
        readonly TextBox txtPreview = new TextBox { Multiline = true, ScrollBars = ScrollBars.Both, WordWrap = false, ReadOnly = true, Dock = DockStyle.Fill, BackColor = SystemColors.Window };
        readonly TextBox txtInstall = new TextBox { Multiline = true, ScrollBars = ScrollBars.Both, WordWrap = false, ReadOnly = true, Dock = DockStyle.Fill, BackColor = SystemColors.Window };
        readonly ListView lvIssues = new ListView { View = View.Details, FullRowSelect = true, Dock = DockStyle.Fill, HeaderStyle = ColumnHeaderStyle.Nonclickable };
        readonly TabControl tabsLeft = new TabControl { Dock = DockStyle.Fill, Multiline = true };
        readonly TabControl tabsRight = new TabControl { Dock = DockStyle.Fill };
        readonly ToolStripStatusLabel status = new ToolStripStatusLabel { Spring = true, TextAlign = ContentAlignment.MiddleLeft };
        readonly Timer timer = new Timer { Interval = 250 };
        readonly Dictionary<string, string> folderPresets = new Dictionary<string, string>();
        readonly Dictionary<string, TabPage> pageOf = new Dictionary<string, TabPage>();
        TabPage issuesTab;
        string currentFile;
        string meshtasticdExe;
        bool loading;

        public string PreviewText { get { return txtPreview.Text; } }
        public void SelectLeftTab(int i) { tabsLeft.SelectedIndex = Math.Max(0, Math.Min(i, tabsLeft.TabCount - 1)); }
        public List<Issue> LastIssues = new List<Issue>();

        public Plat Platform
        {
            get { return PlatInfo.Order[Math.Max(0, cmbPlatform.SelectedIndex)]; }
            set { loading = true; cmbPlatform.SelectedIndex = Array.IndexOf(PlatInfo.Order, value); loading = false; ApplyPlatformEnable(); }
        }

        public MainForm()
        {
            Text = "Generator konfiguracji meshtasticd (config.yaml)";
            Width = 1480;
            Height = 900;
            StartPosition = FormStartPosition.CenterScreen;
            Font = new Font("Segoe UI", 9f);
            try { Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath); } catch { }

            // ---- top bar ----
            var top = new FlowLayoutPanel { Dock = DockStyle.Top, AutoSize = true, Padding = new Padding(6, 6, 6, 2), WrapContents = true };
            foreach (var p in PlatInfo.Order) cmbPlatform.Items.Add(PlatInfo.Name(p));
            cmbPlatform.SelectedIndex = 0;
            cmbPlatform.SelectedIndexChanged += delegate { OnPlatformChanged(); };
            top.Controls.Add(Lbl("Platforma docelowa:"));
            top.Controls.Add(cmbPlatform);
            top.Controls.Add(Btn("Nowa konfiguracja", delegate { NewConfig(true); }, "Wyczyść wszystko i wstaw ustawienia domyślne dla wybranej platformy."));
            top.Controls.Add(Lbl("   Preset sprzętu:"));
            top.Controls.Add(cmbPreset);
            top.Controls.Add(Btn("Zastosuj", delegate { ApplySelectedPreset(); }, "Nałóż preset: sekcje, które preset zawiera, są najpierw czyszczone."));
            top.Controls.Add(Btn("Presety z katalogu…", delegate { PickPresetFolder(); }, "Wczytaj pliki *.yaml (np. bin/config.d z repozytorium lub /etc/meshtasticd/available.d) jako presety."));

            var top2 = new FlowLayoutPanel { Dock = DockStyle.Top, AutoSize = true, Padding = new Padding(6, 0, 6, 4), WrapContents = true };
            top2.Controls.Add(Btn("Otwórz…", delegate { OpenFile(false); }, "Wczytaj istniejący config.yaml (zastępuje bieżące ustawienia)."));
            top2.Controls.Add(Btn("Nałóż plik…", delegate { OpenFile(true); }, "Nałóż inny plik YAML na bieżące ustawienia (jak plik w config.d)."));
            top2.Controls.Add(Btn("Zapisz…", delegate { SaveFile(); }, "Zapisz wygenerowany YAML (UTF-8 bez BOM; końce linii zależne od platformy)."));
            top2.Controls.Add(Btn("Kopiuj YAML", delegate { if (txtPreview.Text.Length > 0) Clipboard.SetText(txtPreview.Text); }, "Skopiuj podgląd do schowka."));
            top2.Controls.Add(Btn("Sprawdź meshtasticd --check…", delegate { RunCheck(); }, "Uruchom lokalny meshtasticd(.exe) z --check na wygenerowanym pliku."));
            top2.Controls.Add(chkComments);
            top2.Controls.Add(chkUnsupported);
            chkComments.CheckedChanged += delegate { Schedule(); };
            chkUnsupported.CheckedChanged += delegate { ApplyPlatformEnable(); Schedule(); };

            // ---- left: one tab per page ----
            foreach (var page in Schema.Pages) {
                var tp = new TabPage(page) { AutoScroll = true, Padding = new Padding(4) };
                var tl = new TableLayoutPanel { ColumnCount = 3, AutoSize = true, AutoSizeMode = AutoSizeMode.GrowAndShrink, Location = new Point(4, 4) };
                tl.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
                tl.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
                tl.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
                foreach (var f in Schema.Fields.Where(x => x.Page == page)) {
                    var fe = new FieldEditor(f, tip);
                    fe.Changed += delegate { if (!loading) Schedule(); };
                    editors[f.FullKey] = fe;
                    editorList.Add(fe);
                    int row = tl.RowCount++;
                    tl.RowStyles.Add(new RowStyle(SizeType.AutoSize));
                    tl.Controls.Add(fe.Include, 0, row);
                    tl.Controls.Add(fe.Editor, 1, row);
                    tl.Controls.Add(fe.Help, 2, row);
                }
                tp.Controls.Add(tl);
                tabsLeft.TabPages.Add(tp);
                pageOf[page] = tp;
            }
            var rawPage = new TabPage("Własny YAML") { Padding = new Padding(4) };
            var rawInfo = new Label {
                Dock = DockStyle.Top, AutoSize = true, MaximumSize = new Size(900, 0), Padding = new Padding(0, 0, 0, 6),
                Text = "Dowolny dodatkowy YAML, scalany z wygenerowanym (np. klucze z nowszych wersji meshtasticd). Klucze, które generator już ustawia, są pomijane z ostrzeżeniem. Tu trafiają też nieznane klucze z otwieranych plików."
            };
            txtRaw.Font = new Font("Consolas", 10f);
            txtRaw.TextChanged += delegate { if (!loading) Schedule(); };
            rawPage.Controls.Add(txtRaw);
            rawPage.Controls.Add(rawInfo);
            tabsLeft.TabPages.Add(rawPage);
            pageOf["raw"] = rawPage;

            // ---- right: preview / issues / install ----
            txtPreview.Font = new Font("Consolas", 10f);
            txtInstall.Font = new Font("Consolas", 9.5f);
            var prevPage = new TabPage("Podgląd YAML");
            prevPage.Controls.Add(txtPreview);
            issuesTab = new TabPage("Walidacja");
            lvIssues.Columns.Add("Poziom", 70);
            lvIssues.Columns.Add("Klucz", 190);
            lvIssues.Columns.Add("Opis", 900);
            lvIssues.DoubleClick += delegate { JumpToIssue(); };
            issuesTab.Controls.Add(lvIssues);
            var instPage = new TabPage("Instalacja");
            instPage.Controls.Add(txtInstall);
            tabsRight.TabPages.Add(prevPage);
            tabsRight.TabPages.Add(issuesTab);
            tabsRight.TabPages.Add(instPage);

            var split = new SplitContainer { Dock = DockStyle.Fill, FixedPanel = FixedPanel.None };
            split.Panel1.Controls.Add(tabsLeft);
            split.Panel2.Controls.Add(tabsRight);

            var strip = new StatusStrip();
            strip.Items.Add(status);

            Controls.Add(split);
            Controls.Add(top2);
            Controls.Add(top);
            Controls.Add(strip);
            Load += delegate { split.SplitterDistance = (int)(ClientSize.Width * 0.62); };

            timer.Tick += delegate { timer.Stop(); Regenerate(); };

            RefreshPresetList();
            TryAutoLoadRepoPresets();
            NewConfig(false);
        }

        static Label Lbl(string t) { return new Label { Text = t, AutoSize = true, Margin = new Padding(3, 7, 3, 3) }; }

        Button Btn(string t, EventHandler h, string help)
        {
            var b = new Button { Text = t, AutoSize = true, Margin = new Padding(3, 2, 3, 2) };
            b.Click += h;
            tip.SetToolTip(b, help);
            return b;
        }

        void Schedule()
        {
            timer.Stop();
            timer.Start();
        }

        // ---------------- platform ----------------
        void OnPlatformChanged()
        {
            if (loading) return;
            ApplyPlatformEnable();
            ApplyPathHints(false);
            if (MessageBox.Show(this, "Zastosować domyślne ustawienia dla platformy " + PlatInfo.Short(Platform) + "?\n(Tak = nowa konfiguracja, Nie = zachowaj bieżące wartości)",
                    "Zmiana platformy", MessageBoxButtons.YesNo, MessageBoxIcon.Question) == DialogResult.Yes)
                NewConfig(false);
            Regenerate();
        }

        public void ApplyPlatformEnable()
        {
            var p = Platform;
            foreach (var e in editorList) e.SetEnabled(chkUnsupported.Checked || (e.F.Plats & p) != 0);
        }

        // Paths in unticked editors follow the platform, so ticking one gives a sensible value.
        void ApplyPathHints(bool force)
        {
            loading = true;
            foreach (var kv in Presets.PathHints(Platform)) {
                FieldEditor e;
                if (!editors.TryGetValue(kv.Key, out e)) continue;
                if (force || !e.Include.Checked) {
                    bool was = e.Include.Checked;
                    e.SetValue(kv.Value);
                    e.Include.Checked = was;
                }
            }
            loading = false;
        }

        public void NewConfig(bool ask)
        {
            if (ask && MessageBox.Show(this, "Wyczyścić wszystkie ustawienia?", "Nowa konfiguracja", MessageBoxButtons.OKCancel, MessageBoxIcon.Question) != DialogResult.OK)
                return;
            loading = true;
            foreach (var e in editorList) e.Reset();
            txtRaw.Text = "";
            loading = false;
            ApplyPathHints(true);
            ApplyPlatformEnable();
            LoadYaml(Yaml.Parse(Presets.PlatformDefaults(Platform)), false, false);
            currentFile = null;
            Regenerate();
        }

        // ---------------- presets ----------------
        void RefreshPresetList()
        {
            cmbPreset.Items.Clear();
            foreach (var p in Presets.BuiltIn) cmbPreset.Items.Add(p.Key);
            foreach (var p in folderPresets.Keys.OrderBy(x => x)) cmbPreset.Items.Add(p);
            if (cmbPreset.Items.Count > 0) cmbPreset.SelectedIndex = 0;
        }

        void TryAutoLoadRepoPresets()
        {
            // When run from tools/meshtasticd-config-gen in a firmware checkout, offer bin/config.d.
            try {
                var dir = new DirectoryInfo(Path.GetDirectoryName(Application.ExecutablePath));
                for (int i = 0; i < 4 && dir != null; i++, dir = dir.Parent) {
                    var cd = Path.Combine(dir.FullName, "bin", "config.d");
                    if (Directory.Exists(cd)) { LoadPresetFolder(cd); return; }
                }
            } catch { }
        }

        void PickPresetFolder()
        {
            using (var dlg = new FolderBrowserDialog { Description = "Katalog z plikami *.yaml (np. bin/config.d lub available.d)" }) {
                if (dlg.ShowDialog(this) != DialogResult.OK) return;
                int n = LoadPresetFolder(dlg.SelectedPath);
                status.Text = "Wczytano " + n + " presetów z " + dlg.SelectedPath;
            }
        }

        int LoadPresetFolder(string dir)
        {
            int n = 0;
            foreach (var file in Directory.GetFiles(dir, "*.yaml", SearchOption.AllDirectories).OrderBy(x => x)) {
                string rel = file.Substring(dir.Length).TrimStart('\\', '/').Replace('\\', '/');
                string name = rel;
                try {
                    var root = Yaml.Parse(File.ReadAllText(file));
                    var nm = root.GetPath(new[] { "Meta", "name" });
                    if (nm != null && nm.IsScalar && nm.Text.Length > 0) name = nm.Text + "  (" + rel + ")";
                } catch { }
                folderPresets["[plik] " + name] = file;
                n++;
            }
            RefreshPresetList();
            return n;
        }

        void ApplySelectedPreset()
        {
            string name = cmbPreset.SelectedItem as string;
            if (name == null) return;
            string text;
            string file;
            if (folderPresets.TryGetValue(name, out file)) text = File.ReadAllText(file);
            else text = Presets.BuiltIn.First(p => p.Key == name).Value;
            try {
                ApplyPresetText(text);
                status.Text = "Zastosowano preset: " + name;
                if (Yaml.Warnings.Count > 0) status.Text += "  |  " + string.Join("; ", Yaml.Warnings);
            } catch (YamlError ex) {
                MessageBox.Show(this, "Błąd w presecie: " + ex.Message, "Preset", MessageBoxButtons.OK, MessageBoxIcon.Error);
            }
        }

        public void ApplyPresetText(string text)
        {
            var root = Yaml.Parse(text);
            root.Remove("Meta");   // describes the preset file, not the config being built
            LoadYaml(root, true, true);
        }

        public void ApplyPresetByName(string name)
        {
            ApplyPresetText(Presets.BuiltIn.First(p => p.Key == name).Value);
        }

        // ---------------- load ----------------
        // overlay: keep current values; clearSections: untick every field of each section the
        // document names before applying it (what a hardware preset should do).
        public void LoadYaml(YNode root, bool overlay, bool clearSections)
        {
            loading = true;
            try {
                if (!overlay) {
                    foreach (var e in editorList) e.Reset();
                    txtRaw.Text = "";
                    ApplyPathHints(true);
                    loading = true;
                }
                if (clearSections)
                    foreach (var kv in root.Map)
                        foreach (var e in editorList.Where(x => x.F.Section == kv.Key)) e.Reset();

                var rest = root.Clone();
                foreach (var e in editorList) {
                    var node = root.GetPath(e.F.Path);
                    if (node == null) continue;
                    if (node.IsScalar && node.IsNull) {
                        rest.RemovePath(e.F.Path);
                        continue;
                    }
                    if (e.SetNode(node)) rest.RemovePath(e.F.Path);
                }
                Prune(rest);
                if (rest.Map.Count > 0) {
                    string extra = Yaml.Emit(rest, null);
                    var merged = MergeRaw(txtRaw.Text, rest);
                    txtRaw.Text = merged ?? (txtRaw.Text.TrimEnd().Length > 0 ? txtRaw.Text.TrimEnd() + "\r\n" + extra.Replace("\n", "\r\n") : extra.Replace("\n", "\r\n"));
                }
            } finally {
                loading = false;
            }
            ApplyPlatformEnable();
            Regenerate();
        }

        static string MergeRaw(string existing, YNode add)
        {
            if (existing.Trim().Length == 0) return null;
            try {
                var cur = Yaml.Parse(existing);
                DeepMerge(cur, add, true);
                return Yaml.Emit(cur, null).Replace("\n", "\r\n");
            } catch (YamlError) {
                return null;
            }
        }

        // Drop empty maps left behind once known keys were taken out; keep empty sections the
        // source wrote on purpose only if nothing of theirs was consumed (they then mean nothing anyway).
        static void Prune(YNode n)
        {
            if (!n.IsMap) return;
            foreach (var kv in n.Map.ToList()) {
                Prune(kv.Value);
                if ((kv.Value.IsMap && kv.Value.Map.Count == 0) || kv.Value.IsNull) n.Remove(kv.Key);
            }
        }

        static void DeepMerge(YNode dst, YNode src, bool overwrite)
        {
            foreach (var kv in src.Map) {
                var cur = dst.Get(kv.Key);
                if (cur != null && cur.IsMap && kv.Value.IsMap) DeepMerge(cur, kv.Value, overwrite);
                else if (cur == null || overwrite) dst.Set(kv.Key, kv.Value.Clone());
            }
        }

        void OpenFile(bool overlay)
        {
            using (var dlg = new OpenFileDialog { Filter = "YAML (*.yaml;*.yml)|*.yaml;*.yml|Wszystkie pliki|*.*", Title = overlay ? "Nałóż plik YAML" : "Otwórz config.yaml" }) {
                if (dlg.ShowDialog(this) != DialogResult.OK) return;
                try {
                    var root = Yaml.Parse(File.ReadAllText(dlg.FileName));
                    var warnings = Yaml.Warnings;
                    LoadYaml(root, overlay, false);
                    if (!overlay) currentFile = dlg.FileName;
                    status.Text = (overlay ? "Nałożono " : "Otwarto ") + dlg.FileName;
                    if (warnings.Count > 0)
                        MessageBox.Show(this, "Plik wczytany, ale:\n\n" + string.Join("\n", warnings), "Ostrzeżenia YAML", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                } catch (YamlError ex) {
                    MessageBox.Show(this, "Nie można odczytać pliku: " + ex.Message, "Błąd YAML", MessageBoxButtons.OK, MessageBoxIcon.Error);
                }
            }
        }

        // ---------------- generate ----------------
        public YNode BuildTree(List<Issue> issues)
        {
            var root = YNode.NewMap();
            var p = Platform;
            foreach (var e in Schema.Fields.Select(f => editors[f.FullKey])) {
                if (!e.Active) continue;
                if (!chkUnsupported.Checked && (e.F.Plats & p) == 0) continue;
                var node = e.GetNode();
                if (node == null) continue;
                root.SetPath(e.F.Path, node);
            }
            if (txtRaw.Text.Trim().Length > 0) {
                try {
                    var raw = Yaml.Parse(txtRaw.Text);
                    MergeRawInto(root, raw, "", issues);
                } catch (YamlError ex) {
                    issues.Add(new Issue(Lvl.Error, "Własny YAML", "Własny YAML nie został dołączony – " + ex.Message));
                }
            }
            // Sections in the order meshtasticd documents them; anything unknown last.
            var order = Schema.Fields.Select(f => f.Section).Distinct().ToList();
            root.Map = root.Map.OrderBy(kv => { int i = order.IndexOf(kv.Key); return i < 0 ? 1000 : i; }).ToList();
            return root;
        }

        static void MergeRawInto(YNode dst, YNode src, string prefix, List<Issue> issues)
        {
            foreach (var kv in src.Map) {
                string path = prefix.Length == 0 ? kv.Key : prefix + "." + kv.Key;
                var cur = dst.Get(kv.Key);
                if (cur == null) {
                    dst.Map.Add(new KeyValuePair<string, YNode>(kv.Key, kv.Value.Clone()));
                    Field f;
                    bool known = Schema.ByKey.TryGetValue(path, out f) || Schema.Fields.Any(x => x.FullKey.StartsWith(path + "."));
                    if (!known && (prefix.Length > 0 || Schema.Fields.Any(x => x.Section == kv.Key) == false) && kv.Key != "Meta")
                        issues.Add(new Issue(Lvl.Info, path, "Własny YAML: klucz " + path + " nie jest znany generatorowi – meshtasticd może go zignorować."));
                } else if (cur.IsMap && kv.Value.IsMap) {
                    MergeRawInto(cur, kv.Value, path, issues);
                } else {
                    issues.Add(new Issue(Lvl.Warn, path, "Własny YAML: " + path + " jest już ustawiony w formularzu – wpis z Własnego YAML pominięty."));
                }
            }
        }

        string HelpFor(string path)
        {
            Field f;
            if (!Schema.ByKey.TryGetValue(path, out f)) return null;
            return f.Help;
        }

        public string Generate(List<Issue> issues)
        {
            var root = BuildTree(issues);
            var sb = new StringBuilder();
            sb.Append("# meshtasticd config.yaml – ").Append(PlatInfo.Short(Platform)).Append('\n');
            sb.Append("# Wygenerowano ").Append(DateTime.Now.ToString("yyyy-MM-dd HH:mm")).Append(" generatorem konfiguracji meshtasticd.\n");
            sb.Append("# Sprawdź przed użyciem: meshtasticd --check -c <ten plik>\n");
            sb.Append("---\n");
            if (root.Map.Count == 0) sb.Append("# (pusta konfiguracja – zaznacz opcje po lewej)\n");
            else sb.Append(Yaml.Emit(root, chkComments.Checked ? (Func<string, string>)HelpFor : null));
            return sb.ToString();
        }

        public void Regenerate()
        {
            var issues = new List<Issue>();
            string yaml = Generate(issues);
            txtPreview.Text = yaml.Replace("\n", "\r\n");

            // Round-trip through the parser: what we emit must read back.
            try { Yaml.Parse(yaml); } catch (YamlError ex) { issues.Add(new Issue(Lvl.Error, "", "Wygenerowany YAML nie parsuje się (błąd generatora): " + ex.Message)); }

            var v = new Validator(editors, Platform, chkUnsupported.Checked);
            v.Run();
            issues.AddRange(v.Issues);
            LastIssues = issues;

            lvIssues.BeginUpdate();
            lvIssues.Items.Clear();
            foreach (var i in issues.OrderBy(x => x.Level)) {
                var it = new ListViewItem(i.Level == Lvl.Error ? "BŁĄD" : i.Level == Lvl.Warn ? "Uwaga" : "Info");
                it.SubItems.Add(i.Key);
                it.SubItems.Add(i.Text);
                it.ForeColor = i.Level == Lvl.Error ? Color.Firebrick : i.Level == Lvl.Warn ? Color.DarkOrange : SystemColors.GrayText;
                it.Tag = i;
                lvIssues.Items.Add(it);
            }
            lvIssues.EndUpdate();

            int err = issues.Count(x => x.Level == Lvl.Error), warn = issues.Count(x => x.Level == Lvl.Warn);
            issuesTab.Text = "Walidacja (" + err + " / " + warn + ")";
            status.Text = (err == 0 && warn == 0 ? "Bez błędów" : err + " błędów, " + warn + " ostrzeżeń") +
                          "  |  " + editorList.Count(e => e.Active) + " ustawionych kluczy  |  " + PlatInfo.Name(Platform) +
                          (currentFile != null ? "  |  " + currentFile : "");
            txtInstall.Text = Presets.Install(Platform, currentFile != null ? Path.GetFileName(currentFile) : "config.yaml").Replace("\n", "\r\n").Replace("\r\r\n", "\r\n");
        }

        void JumpToIssue()
        {
            if (lvIssues.SelectedItems.Count == 0) return;
            var i = (Issue)lvIssues.SelectedItems[0].Tag;
            FieldEditor e;
            if (i.Key != null && editors.TryGetValue(i.Key, out e)) {
                tabsLeft.SelectedTab = pageOf[e.F.Page];
                ((ScrollableControl)pageOf[e.F.Page]).ScrollControlIntoView(e.Include);
                e.Editor.Focus();
            } else if (i.Key == "Własny YAML") tabsLeft.SelectedTab = pageOf["raw"];
        }

        // ---------------- save / check ----------------
        public string FileText()
        {
            string yaml = Generate(new List<Issue>());
            return Platform == Plat.Windows ? yaml.Replace("\n", "\r\n") : yaml;
        }

        void SaveFile()
        {
            Regenerate();
            int err = LastIssues.Count(x => x.Level == Lvl.Error);
            if (err > 0 && MessageBox.Show(this, "Konfiguracja ma " + err + " błędów (zakładka Walidacja). Zapisać mimo to?", "Zapis",
                    MessageBoxButtons.YesNo, MessageBoxIcon.Warning) != DialogResult.Yes)
                return;
            using (var dlg = new SaveFileDialog { Filter = "YAML (*.yaml)|*.yaml|Wszystkie pliki|*.*", FileName = currentFile != null ? Path.GetFileName(currentFile) : "config.yaml" }) {
                if (currentFile != null) dlg.InitialDirectory = Path.GetDirectoryName(currentFile);
                if (dlg.ShowDialog(this) != DialogResult.OK) return;
                File.WriteAllText(dlg.FileName, FileText(), new UTF8Encoding(false));
                currentFile = dlg.FileName;
                Regenerate();
                status.Text = "Zapisano " + dlg.FileName;
            }
        }

        void RunCheck()
        {
            if (meshtasticdExe == null || !File.Exists(meshtasticdExe)) {
                string def = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles), "Meshtastic", "meshtasticd.exe");
                if (File.Exists(def)) meshtasticdExe = def;
                else {
                    using (var dlg = new OpenFileDialog { Filter = "meshtasticd|meshtasticd*.exe;meshtasticd|Wszystkie pliki|*.*", Title = "Wskaż meshtasticd.exe" }) {
                        if (dlg.ShowDialog(this) != DialogResult.OK) return;
                        meshtasticdExe = dlg.FileName;
                    }
                }
            }
            string tmp = Path.Combine(Path.GetTempPath(), "meshtasticd-config-check.yaml");
            File.WriteAllText(tmp, FileText(), new UTF8Encoding(false));
            string output;
            try {
                var psi = new ProcessStartInfo(meshtasticdExe, "--check -c \"" + tmp + "\"") {
                    UseShellExecute = false, RedirectStandardOutput = true, RedirectStandardError = true, CreateNoWindow = true,
                    WorkingDirectory = Path.GetDirectoryName(meshtasticdExe)
                };
                using (var proc = Process.Start(psi)) {
                    var so = proc.StandardOutput.ReadToEndAsync();
                    var se = proc.StandardError.ReadToEndAsync();
                    if (!proc.WaitForExit(20000)) { try { proc.Kill(); } catch { } }
                    output = so.Result + se.Result + "\r\n[kod wyjścia " + (proc.HasExited ? proc.ExitCode.ToString() : "timeout") + "]";
                }
            } catch (Exception ex) {
                output = "Nie udało się uruchomić " + meshtasticdExe + ": " + ex.Message;
            }
            if (Platform != Plat.Windows)
                output = "Uwaga: sprawdzasz konfigurację dla " + PlatInfo.Short(Platform) + " programem z Windows – ścieżki i urządzenia hosta będą zgłaszane jako brakujące.\r\n\r\n" + output;
            using (var f = new Form { Text = "meshtasticd --check", Width = 900, Height = 600, StartPosition = FormStartPosition.CenterParent }) {
                f.Controls.Add(new TextBox { Multiline = true, ReadOnly = true, ScrollBars = ScrollBars.Both, Dock = DockStyle.Fill, Font = new Font("Consolas", 9.5f), Text = output.Replace("\r\n", "\n").Replace("\n", "\r\n") });
                f.ShowDialog(this);
            }
        }
    }

    static class Program
    {
        [STAThread]
        static int Main(string[] args)
        {
            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            if (args.Length >= 2 && args[0] == "--selftest") return SelfTest.Run(args[1], args.Length >= 3 ? args[2] : null);
            if (args.Length >= 2 && args[0] == "--screenshot") return SelfTest.Screenshot(args[1], args.Length >= 3 ? int.Parse(args[2]) : 0, args.Length >= 4 ? args[3] : null);
            if (args.Length == 4 && args[0] == "--convert") return SelfTest.Convert(args[1], args[2], args[3]);
            Application.Run(new MainForm());
            return 0;
        }
    }

    // Headless check used during development: generates a config for every platform x preset,
    // re-reads each one through the importer and confirms nothing is lost, and round-trips the
    // sample files from bin/config.d. Writes the files and report.txt into the output folder.
    static class SelfTest
    {
        public static int Run(string outDir, string samplesDir)
        {
            Directory.CreateDirectory(outDir);
            var report = new StringBuilder();
            int failures = 0;
            using (var form = new MainForm()) {
                foreach (var plat in PlatInfo.Order) {
                    form.Platform = plat;
                    foreach (var preset in Presets.BuiltIn) {
                        form.NewConfig(false);
                        form.ApplyPresetByName(preset.Key);
                        string text = form.FileText();
                        string name = PlatInfo.Short(plat) + "__" + Regex.Replace(preset.Key, "[^A-Za-z0-9]+", "_").Trim('_') + ".yaml";
                        File.WriteAllText(Path.Combine(outDir, name), text, new UTF8Encoding(false));
                        failures += RoundTrip(form, text, name, report);
                        report.AppendLine(name + ": " + form.LastIssues.Count(i => i.Level == Lvl.Error) + " err, " + form.LastIssues.Count(i => i.Level == Lvl.Warn) + " warn");
                        foreach (var i in form.LastIssues.Where(i => i.Level != Lvl.Info)) report.AppendLine("    " + i.Level + " " + i.Key + ": " + i.Text);
                    }
                }
                if (samplesDir != null) {
                    form.Platform = Plat.Linux;
                    foreach (var file in Directory.GetFiles(samplesDir, "*.yaml", SearchOption.AllDirectories).OrderBy(x => x)) {
                        string src = File.ReadAllText(file);
                        YNode root;
                        try { root = Yaml.Parse(src); } catch (YamlError ex) { report.AppendLine("PARSE FAIL " + file + ": " + ex.Message); failures++; continue; }
                        foreach (var w in Yaml.Warnings) report.AppendLine("YAML WARN " + file + ": " + w);
                        form.LoadYaml(root, false, false);
                        var regenerated = Yaml.Parse(form.FileText());
                        string diff = Compare(Normalize(root), Normalize(regenerated), "");
                        if (diff != null) { report.AppendLine("SAMPLE DIFF " + file + ": " + diff); failures++; }
                    }
                    report.AppendLine("samples checked: " + Directory.GetFiles(samplesDir, "*.yaml", SearchOption.AllDirectories).Length);
                }
            }
            report.AppendLine(failures == 0 ? "SELFTEST OK" : "SELFTEST FAILURES: " + failures);
            File.WriteAllText(Path.Combine(outDir, "report.txt"), report.ToString(), new UTF8Encoding(false));
            return failures == 0 ? 0 : 1;
        }

        // --convert <linux|openwrt|macos|windows> <in.yaml> <out.yaml>: read a config, write it back as
        // this tool generates it for that platform, and list the findings in <out.yaml>.issues.txt.
        // Exit code: 0 clean, 1 warnings, 2 errors, 3 unreadable input.
        public static int Convert(string platform, string input, string output)
        {
            Plat plat = PlatInfo.Order.FirstOrDefault(p => string.Equals(PlatInfo.Short(p), platform, StringComparison.OrdinalIgnoreCase));
            if (plat == Plat.None) plat = Plat.Linux;
            using (var form = new MainForm()) {
                form.Platform = plat;
                YNode root;
                try { root = Yaml.Parse(File.ReadAllText(input)); } catch (Exception ex) {
                    File.WriteAllText(output + ".issues.txt", "ERROR " + ex.Message + "\n", new UTF8Encoding(false));
                    return 3;
                }
                var warnings = Yaml.Warnings;
                form.LoadYaml(root, false, false);
                File.WriteAllText(output, form.FileText(), new UTF8Encoding(false));
                var sb = new StringBuilder();
                foreach (var w in warnings) sb.Append("Warn YAML: ").Append(w).Append('\n');
                foreach (var i in form.LastIssues) sb.Append(i.Level).Append(' ').Append(i.Key).Append(": ").Append(i.Text).Append('\n');
                File.WriteAllText(output + ".issues.txt", sb.ToString(), new UTF8Encoding(false));
                if (form.LastIssues.Any(i => i.Level == Lvl.Error)) return 2;
                return form.LastIssues.Any(i => i.Level == Lvl.Warn) || warnings.Count > 0 ? 1 : 0;
            }
        }

        // --screenshot <png> [left tab] [preset]: render the window to a PNG (development aid).
        public static int Screenshot(string png, int tab, string preset)
        {
            using (var form = new MainForm()) {
                form.StartPosition = FormStartPosition.Manual;
                form.Location = new Point(-4000, -4000);
                form.ShowInTaskbar = false;
                form.Show();
                if (preset != null) form.ApplyPresetByName(Presets.BuiltIn.First(p => p.Key.StartsWith(preset)).Key);
                form.SelectLeftTab(tab);
                for (int i = 0; i < 20; i++) { Application.DoEvents(); System.Threading.Thread.Sleep(20); }
                using (var bmp = new Bitmap(form.Width, form.Height)) {
                    form.DrawToBitmap(bmp, new Rectangle(0, 0, form.Width, form.Height));
                    bmp.Save(png, System.Drawing.Imaging.ImageFormat.Png);
                }
                form.Close();
            }
            return 0;
        }

        static int RoundTrip(MainForm form, string text, string name, StringBuilder report)
        {
            var first = Yaml.Parse(text);
            form.LoadYaml(first, false, false);
            var second = Yaml.Parse(form.FileText());
            string diff = Compare(Normalize(first), Normalize(second), "");
            if (diff == null) return 0;
            report.AppendLine("ROUNDTRIP DIFF " + name + ": " + diff);
            return 1;
        }

        // Comparable form: scalars by text, IgnoreRelayNodes "!x" as "0xx", flow/block style ignored.
        static YNode Normalize(YNode n)
        {
            var c = n.Clone();
            var ign = c.GetPath(new[] { "Lora", "IgnoreRelayNodes" });
            if (ign != null && ign.IsSeq) foreach (var s in ign.Seq) s.Text = FieldEditor.NodeNumToHex(s.Text);
            c.Remove("Meta");
            return c;
        }

        static string Compare(YNode a, YNode b, string path)
        {
            if (a.Kind != b.Kind) {
                // A one-element list written as a scalar reads the same for list keys.
                return path + ": kind " + a.Kind + " vs " + b.Kind;
            }
            if (a.IsScalar) return a.Text == b.Text ? null : path + ": '" + a.Text + "' vs '" + b.Text + "'";
            if (a.IsSeq) {
                if (a.Seq.Count != b.Seq.Count) return path + ": " + a.Seq.Count + " vs " + b.Seq.Count + " items";
                for (int i = 0; i < a.Seq.Count; i++) { var d = Compare(a.Seq[i], b.Seq[i], path + "[" + i + "]"); if (d != null) return d; }
                return null;
            }
            foreach (var kv in a.Map) {
                var o = b.Get(kv.Key);
                if (o == null) {
                    if (kv.Value.IsNull || (kv.Value.IsMap && kv.Value.Map.Count == 0)) continue;   // empty section
                    return path + "." + kv.Key + " missing";
                }
                var d = Compare(kv.Value, o, path + "." + kv.Key);
                if (d != null) return d;
            }
            foreach (var kv in b.Map) if (a.Get(kv.Key) == null) return path + "." + kv.Key + " extra";
            return null;
        }
    }
}
