import sys, time, serial

port = sys.argv[1]
out  = sys.argv[2] if len(sys.argv) > 2 else "data_mentah.txt"
baud = 115200

ser = serial.Serial()
ser.port = port
ser.baudrate = baud
ser.timeout = 1
ser.dtr = False          # jangan sentuh jalur reset
ser.rts = False
ser.open()
ser.reset_input_buffer()

print(f"Merekam {port} -> {out}.")
print("SEKARANG tekan tombol EN/RST di ESP32 sekali. Menunggu data...")

n = 0
n_end = 0
t_start = time.time()
t_last = time.time()
warned = False

with open(out, "wb") as f:
    while True:
        line = ser.readline()
        if not line:
            if time.time() - t_last > 30 and not warned:
                print("\nPERINGATAN: 30 detik tidak ada data.")
                warned = True
            continue
        t_last = time.time(); warned = False
        f.write(line); f.flush()
        n += 1
        if line.startswith(b"#SESSION "):
            print(line.decode(errors="replace").strip())
        if line.startswith(b"#END,"):
            n_end += 1
            print(f"kombinasi selesai: {n_end} ({(time.time()-t_start)/60:.1f} menit)")
        if b"#SESSION_DONE" in line:
            break
print(f"\nSelesai. {n} baris, {n_end} kombinasi, tersimpan di {out}")