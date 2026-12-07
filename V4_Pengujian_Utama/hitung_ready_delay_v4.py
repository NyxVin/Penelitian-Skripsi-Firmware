import argparse
import sys
from pathlib import Path

import numpy as np
import pandas as pd

# =====================================================
# 1. ARGUMEN
#    python hitung_ready_delay_v4_revisi.py uji_v4rev_full.txt
#    python hitung_ready_delay_v4_revisi.py uji_v4rev_full.txt --session d6918189
# =====================================================

ap = argparse.ArgumentParser()
ap.add_argument("input")
ap.add_argument("--session", default=None, help="id sesi; default = sesi dengan baris terbanyak")
ap.add_argument("--exp-total", type=int, default=360)
ap.add_argument("--per-exp", type=int, default=500)
args = ap.parse_args()

file_input = Path(args.input)
if not file_input.exists():
    print(f"File tidak ditemukan: {file_input}")
    sys.exit(1)

# =====================================================
# 2. SUSUNAN KOLOM DATA V4
# =====================================================

columns = [
    "experiment_id", "session_id", "release_mode", "affinity",
    "workload_target", "workload_actual", "competitor_count",
    "competitor_priority", "priority_level", "main_priority",
    "main_period_ms", "offset_idx", "offset_us", "sample_no",
    "ideal_release_us", "ready_us", "start_us", "finish_us",
    "tst_cyc", "tst_us", "jitter_us", "dispatch_us", "execution_us",
    "main_core", "prev_task", "deadline_miss", "overrun",
    "total_iterations", "tst_valid", "jitter_valid", "invalid_reason",
]

df = pd.read_csv(
    file_input,
    header=None,
    names=columns,
    comment="#",
    skip_blank_lines=True,
    on_bad_lines="skip",
    engine="python",
    encoding="latin1",
)

numeric_columns = [
    "experiment_id", "workload_target", "workload_actual", "competitor_count",
    "competitor_priority", "main_priority", "main_period_ms", "offset_idx",
    "offset_us", "sample_no", "ideal_release_us", "ready_us", "start_us",
    "finish_us", "tst_cyc", "tst_us", "jitter_us", "dispatch_us",
    "execution_us", "main_core", "deadline_miss", "overrun",
    "total_iterations", "tst_valid", "jitter_valid",
]
for col in numeric_columns:
    df[col] = pd.to_numeric(df[col], errors="coerce")

# buang baris yang bukan data (header, log boot, dsb.)
df = df.dropna(subset=["experiment_id", "sample_no"]).copy()
df["session_id"] = df["session_id"].astype(str)

# =====================================================
# 3. PILIH SESI UTAMA, BUANG BARIS GANDA, CEK KELENGKAPAN
# =====================================================

laporan = []


def catat(teks):
    laporan.append(teks)
    print(teks)


hit = df["session_id"].value_counts()
catat("Sesi di berkas (jumlah baris): " + ", ".join(f"{k}={v}" for k, v in hit.items()))
sesi = args.session if args.session else hit.index[0]
catat(("Sesi dipilih manual: " if args.session else "Sesi utama (baris terbanyak): ") + str(sesi))

df = df[df["session_id"] == str(sesi)].copy()
if df.empty:
    print("Sesi tidak ditemukan.")
    sys.exit(1)

n_awal = len(df)
df = df.drop_duplicates(subset=["experiment_id", "offset_idx", "sample_no"], keep="first").copy()
catat(f"Baris sesi: {n_awal}, baris ganda dibuang: {n_awal - len(df)}, baris dipakai: {len(df)}")

cnt = df.groupby("experiment_id").size()
hilang = sorted(set(range(1, args.exp_total + 1)) - set(cnt.index.astype(int)))
catat(f"Kombinasi ada: {len(cnt)} dari {args.exp_total}. Hilang: {hilang[:20] if hilang else 'tidak ada'}")
tidak = cnt[cnt != args.per_exp]
if len(tidak):
    catat("Kombinasi dengan jumlah baris != %d: %s" %
          (args.per_exp, ", ".join(f"{int(k)}({v})" for k, v in tidak.head(20).items())))
else:
    catat(f"Semua kombinasi punya tepat {args.per_exp} baris.")

# =====================================================
# 4. SAMPEL VALID
# =====================================================

valid_mask = (
    (df["jitter_valid"] == 1)
    & df["ideal_release_us"].notna()
    & df["ready_us"].notna()
    & df["start_us"].notna()
    & df["jitter_us"].notna()
)

# =====================================================
# 5. HITUNG WAKTU TUNGGU DAN KETERLAMBATAN READY (rumus yang sama dengan kode sebelumnya)
# =====================================================

# waktu tunggu = waktu mulai aktual - waktu Ready
df["wait_calculated_us"] = df["start_us"] - df["ready_us"]

# keterlambatan Ready = jitter - waktu tunggu
df["ready_delay_us"] = df["jitter_us"] - df["wait_calculated_us"]

# pemeriksaan 1: waktu tunggu hitungan vs dispatch_us yang tercatat
df["wait_check_diff_us"] = df["wait_calculated_us"] - df["dispatch_us"]

# pemeriksaan 2 (identitas): ready_delay = ready_us - ideal_release_us
df["ready_delay_check_us"] = df["ready_delay_us"] - (df["ready_us"] - df["ideal_release_us"])

# pemeriksaan 3 (TAMBAHAN, bebas dari jangkar sampel pertama): jadwal ideal dari nilai terkecil
# (ready_us - sample_no x periode) per kombinasi dan run, sama dengan firmware v5
per_us = df["main_period_ms"] * 1000.0
df["_base"] = df["ready_us"] - df["sample_no"] * per_us
anchor_min = df.groupby(["experiment_id", "offset_idx"])["_base"].transform("min")
df["ready_delay_min_us"] = df["ready_us"] - (anchor_min + df["sample_no"] * per_us)
df = df.drop(columns=["_base"])

# =====================================================
# 6. SIMPAN HASIL PER SAMPEL
# =====================================================

output_detail = file_input.with_name(file_input.stem + "_hasil_ready_delay.csv")
df.to_csv(output_detail, index=False)

valid_df = df.loc[valid_mask].copy()
if valid_df.empty:
    print("Tidak ditemukan sampel jitter valid untuk dihitung.")
    sys.exit(1)

# =====================================================
# 7. TABEL STATISTIK (keterlambatan Ready, waktu tunggu, jitter)
# =====================================================


def statistik(data, by):
    d = data.copy()
    if by is None:
        d["semua"] = "semua"
        by = ["semua"]
    aggs = {}
    for kol, nama in [("ready_delay_us", "ready_delay"),
                      ("wait_calculated_us", "waktu_tunggu"),
                      ("jitter_us", "jitter")]:
        aggs[f"{nama}_n"] = (kol, "count")
        aggs[f"{nama}_mean"] = (kol, "mean")
        aggs[f"{nama}_median"] = (kol, "median")
        aggs[f"{nama}_std"] = (kol, "std")
        aggs[f"{nama}_min"] = (kol, "min")
        aggs[f"{nama}_max"] = (kol, "max")
        aggs[f"{nama}_p95"] = (kol, lambda x: x.quantile(0.95))
        aggs[f"{nama}_p99"] = (kol, lambda x: x.quantile(0.99))
    aggs["ready_delay_jumlah_nol"] = ("ready_delay_us", lambda x: (x == 0).sum())
    aggs["ready_delay_jumlah_nonzero"] = ("ready_delay_us", lambda x: (x != 0).sum())
    t = d.groupby(by).agg(**aggs).reset_index()
    for nama in ["ready_delay", "waktu_tunggu", "jitter"]:
        m = t[f"{nama}_mean"]
        t[f"{nama}_cv_persen"] = np.where(m != 0, t[f"{nama}_std"] / m * 100.0, np.nan)
    t["ready_delay_persen_nol"] = t["ready_delay_jumlah_nol"] / t["ready_delay_n"] * 100.0
    return t.round(3)


group_columns = ["affinity", "workload_target", "competitor_count", "competitor_priority", "main_period_ms"]

summary_all = statistik(valid_df, None)
summary_affinity = statistik(valid_df, ["affinity"])
summary_condition = statistik(valid_df, group_columns)
summary_prev = statistik(valid_df, ["affinity", "prev_task"])

# sebaran waktu tunggu per affinity (apakah mengumpul di sekitar 770 us?)
bins = [-np.inf, 10, 100, 500, 700, 850, np.inf]
lab = ["<=10", "10-100", "100-500", "500-700", "700-850", ">850"]
kelas = pd.cut(valid_df["wait_calculated_us"], bins=bins, labels=lab)
sebaran = pd.crosstab(valid_df["affinity"], kelas, normalize="index").mul(100).round(2)

stem = file_input.stem
summary_all.to_csv(file_input.with_name(stem + "_statistik_keseluruhan.csv"), index=False)
summary_affinity.to_csv(file_input.with_name(stem + "_statistik_ready_delay_affinity.csv"), index=False)
summary_condition.to_csv(file_input.with_name(stem + "_statistik_ready_delay_kondisi.csv"), index=False)
summary_prev.to_csv(file_input.with_name(stem + "_statistik_affinity_prev_task.csv"), index=False)
sebaran.to_csv(file_input.with_name(stem + "_sebaran_waktu_tunggu_persen.csv"))

# =====================================================
# 8. LAPORAN
# =====================================================

print("\n========== HASIL PENGOLAHAN READY DELAY ==========")
catat(f"Total baris data (sesi utama): {len(df)}")
catat(f"Sampel jitter valid: {len(valid_df)}")
catat(f"Sampel tidak valid: {len(df) - len(valid_df)}")

print("\nStatistik keseluruhan (us):")
print(summary_all.T.to_string(header=False))
print("\nStatistik per affinity (us):")
print(summary_affinity.T.to_string(header=False))
print("\nSebaran waktu tunggu per affinity (%):")
print(sebaran.to_string())

print("\n========== PEMERIKSAAN ==========")
catat("Waktu tunggu hitungan vs dispatch_us, jumlah selisih > 0,001 us: %d, selisih maks: %.4f us" %
      ((valid_df["wait_check_diff_us"].abs() > 0.001).sum(), valid_df["wait_check_diff_us"].abs().max()))
catat("Identitas ready_delay = ready_us - ideal_release_us, ketidaksesuaian: %d" %
      (valid_df["ready_delay_check_us"].abs() > 0.001).sum())
d2 = valid_df["ready_delay_min_us"] - valid_df["ready_delay_us"]
catat("Ready delay jangkar minimum - jangkar pertama: median %.2f, min %.2f, maks %.2f us" %
      (d2.median(), d2.min(), d2.max()))
catat("Ready delay tepat 0 us: %.3f%% dari sampel valid; <= 1 us: %.3f%%; <= 10 us: %.3f%%" %
      (100 * (valid_df["ready_delay_us"] == 0).mean(),
       100 * (valid_df["ready_delay_us"].abs() <= 1).mean(),
       100 * (valid_df["ready_delay_us"].abs() <= 10).mean()))
if valid_df["jitter_us"].mean() != 0:
    catat("Porsi ready delay terhadap jitter: %.4f%%" %
          (100 * valid_df["ready_delay_us"].mean() / valid_df["jitter_us"].mean()))

for nama, f in [("laporan", file_input.with_name(stem + "_laporan.txt"))]:
    f.write_text("\n".join(laporan) + "\n", encoding="utf-8")

print("\nFile hasil disimpan di folder:", file_input.resolve().parent)
print("Pengolahan selesai.")