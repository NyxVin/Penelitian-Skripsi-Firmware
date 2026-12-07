# -*- coding: utf-8 -*-
"""Pengolahan Lampiran 2–4 skripsi FreeRTOS ESP32.
Jalankan: python olah_lampiran.py --raw uji_v4rev_full.txt --calib calib_table.h
Output: Rekap_Lampiran.xlsx
"""
import argparse, csv, re
from pathlib import Path
import pandas as pd

COLS = 'experiment_id,session_id,release_mode,affinity,workload_target,workload_actual,competitor_count,competitor_priority,priority_level,main_priority,main_period_ms,offset_idx,offset_us,sample_no,ideal_release_us,ready_us,start_us,finish_us,tst_cyc,tst_us,jitter_us,dispatch_us,execution_us,main_core,prev_task,deadline_miss,overrun,total_iterations,tst_valid,jitter_valid,invalid_reason'.split(',')

def read_source(path):
    lines = Path(path).read_text(encoding='utf-8', errors='replace').splitlines()
    complete = re.findall(r'^#SESSION_DONE\s+(\S+)', '\n'.join(lines), re.M)
    sessions = re.findall(r'^#SESSION\s+(\S+)', '\n'.join(lines), re.M)
    if not complete:
        raise SystemExit('Tidak ditemukan #SESSION_DONE. Sesi belum lengkap; data tidak diproses.')
    sid = complete[-1]
    if sid not in sessions: raise SystemExit(f'Sesi lengkap {sid} tidak memiliki #SESSION.')
    rows=[]; cpu_run=[]; cpu_ts=[]
    for line in lines:
        if line.startswith('#CPURUN') and f'id=' in line:
            d=dict(re.findall(r'(\w+)=([^ ]+)',line)); d['session_id']=sid; cpu_run.append(d)
        elif line.startswith('#CPUTS'):
            d=dict(re.findall(r'(\w+)=([^ ]+)',line)); d['session_id']=sid; cpu_ts.append(d)
        elif line and not line.startswith('#') and not line.startswith('experiment_id,'):
            vals=next(csv.reader([line]))
            if len(vals)==31 and vals[1]==sid:
                rows.append(dict(zip(COLS, vals)))
    df=pd.DataFrame(rows)
    if df.empty: raise SystemExit(f'Tidak ada data CSV untuk sesi lengkap {sid}.')
    num=['experiment_id','workload_target','workload_actual','competitor_count','competitor_priority','main_priority','main_period_ms','offset_idx','offset_us','sample_no','ideal_release_us','ready_us','start_us','finish_us','tst_cyc','tst_us','jitter_us','dispatch_us','execution_us','main_core','deadline_miss','overrun','total_iterations','tst_valid','jitter_valid']
    for c in num: df[c]=pd.to_numeric(df[c],errors='coerce')
    # #CPURUN pada awal file memuat dua run parsial dari sesi sebelumnya;
    # deduplikasi (id, off) mempertahankan rekaman terakhir dari sesi lengkap.
    cpu_run = list({(r.get('id'), r.get('off')): r for r in cpu_run}.values())
    for d in (cpu_run,cpu_ts):
        for r in d:
            for k,v in list(r.items()):
                if k not in ('session_id','mode'): 
                    try:r[k]=float(v)
                    except:pass
    return df,pd.DataFrame(cpu_run),pd.DataFrame(cpu_ts),sid

def read_calib(path):
    txt=Path(path).read_text(encoding='utf-8',errors='replace')
    entries=[tuple(map(int,m)) for m in re.findall(r'\{([01]),\s*(20|50|80),\s*([1-4]),\s*([4-6]),\s*(\d+),\s*(\d+)\}',txt)]
    if len(entries)!=72: raise SystemExit(f'CALIB_TABLE seharusnya 72 baris, ditemukan {len(entries)}.')
    c=pd.DataFrame(entries,columns=['pinned_code','target_load_pct','competitor_count','competitor_priority','iterations_per_burst','actual_x100'])
    c['Affinity']=c.pinned_code.map({1:'Pinned',0:'Unpinned'}); c['Beban target (%)']=c.target_load_pct; c['Beban aktual (%)']=c.actual_x100/100
    c['Waktu burst (µs)']=1400.0
    c['Toleransi ±1 poin']=((c['Beban aktual (%)']-c.target_load_pct).abs()<=1).map({True:'Ya',False:'Tidak'})
    return c[['Affinity','Beban target (%)','competitor_count','competitor_priority','iterations_per_burst','Waktu burst (µs)','Beban aktual (%)','Toleransi ±1 poin','pinned_code','actual_x100']].rename(columns={'competitor_count':'Task pesaing','competitor_priority':'Prioritas pesaing','iterations_per_burst':'Iterasi per Task'})

def main():
    ap=argparse.ArgumentParser(); ap.add_argument('--raw',default='uji_v4rev_full.txt'); ap.add_argument('--calib',default='calib_table.h'); ap.add_argument('--out',default='Rekap_Lampiran.xlsx'); a=ap.parse_args()
    df,cr,ts,sid=read_source(a.raw); cal=read_calib(a.calib)
    # Lampiran 2: satu baris per 360 kombinasi. TST dan jitter dihitung hanya dari sampel valid masing-masing.
    keys=['experiment_id','affinity','workload_target','competitor_count','competitor_priority','main_period_ms']
    out=[]
    for key,g in df.groupby(keys,sort=True):
        tv=g[g.tst_valid==1].tst_us.dropna(); jv=g[g.jitter_valid==1].jitter_us.dropna()
        out.append(dict(zip(keys,key)) | {'n TST valid':len(tv),'n jitter valid':len(jv),'Jitter rata-rata (µs)':jv.mean(),'Jitter median (µs)':jv.median(),'SD jitter (µs)':jv.std(ddof=1),'P95 jitter (µs)':jv.quantile(.95),'P99 jitter (µs)':jv.quantile(.99),'TST rata-rata (µs)':tv.mean(),'SD TST (µs)':tv.std(ddof=1),'Deadline miss':g.deadline_miss.eq(1).sum(),'Overrun':g.overrun.eq(1).sum()})
    app2=pd.DataFrame(out).rename(columns={'experiment_id':'No.','affinity':'Affinity','workload_target':'Beban (%)','competitor_count':'Pesaing','competitor_priority':'Prioritas','main_period_ms':'Periode (ms)'})
    app2['Affinity']=app2.Affinity.str.title()
    # Lampiran 3: CPU per kombinasi dari rerata lima #CPURUN; time series per detik dari #CPUTS.
    if not cr.empty:
        for c in ['id','off','win_ms','core0','core1','comp','main']: cr[c]=pd.to_numeric(cr[c],errors='coerce')
        cr=cr.dropna(subset=['id','core0','core1'])
        cr['id']=cr.id.astype(int)
        combo=df.drop_duplicates('experiment_id').set_index('experiment_id')
        cr=cr.join(combo[['affinity','workload_target','competitor_count','competitor_priority','main_period_ms','workload_actual']],on='id')
        app3=cr.groupby(['id','affinity','workload_target','competitor_count','competitor_priority','main_period_ms'],as_index=False).agg({'core0':'mean','core1':'mean','comp':'mean','main':'mean','win_ms':'mean','off':'count'})
        app3=app3.rename(columns={'id':'No.','affinity':'Affinity','workload_target':'Beban (%)','competitor_count':'Pesaing','competitor_priority':'Prioritas','main_period_ms':'Periode (ms)','core0':'Core 0 (%)','core1':'Core 1 (%)','comp':'Pesaing (%)','main':'Task utama (%)','off':'Jumlah run valid'})
    else: app3=pd.DataFrame()
    if not ts.empty:
        for c in ['id','t','core0','core1','comp','main']: ts[c]=pd.to_numeric(ts[c],errors='coerce')
        ts['id']=ts.id.astype(int)
        ts=ts.merge(df.drop_duplicates('experiment_id')[['experiment_id','affinity','workload_target','competitor_count','competitor_priority','main_period_ms']],left_on='id',right_on='experiment_id',how='left')
        app3ts=ts.rename(columns={'id':'No.','t':'t (detik)','affinity':'Affinity','workload_target':'Beban (%)','competitor_count':'Pesaing','competitor_priority':'Prioritas','main_period_ms':'Periode (ms)','core0':'Core 0 (%)','core1':'Core 1 (%)','comp':'Pesaing (%)','main':'Task utama (%)'}).drop(columns=['experiment_id'],errors='ignore')
    else: app3ts=pd.DataFrame()
    # Lampiran 4: tabel kalibrasi persis dari 72 entri header C; validasi beban aktual terukur dari CSV.
    validation=df.groupby(['affinity','workload_target'],as_index=False).workload_actual.agg(['mean','min','max','std']).reset_index()
    validation=validation.rename(columns={'affinity':'Kondisi','workload_target':'Target (%)','mean':'Rata-rata (%)','min':'Minimum (%)','max':'Maksimum (%)','std':'Simpangan baku (poin)'})
    validation['Kondisi']=validation.Kondisi.str.title()
    validation['Simpangan dari target (poin)']=(validation['Rata-rata (%)']-validation['Target (%)']).abs()
    audit=pd.DataFrame([{'Item':'Sesi diproses','Nilai':sid},{'Item':'Jumlah baris sampel','Nilai':len(df)},{'Item':'Jumlah kombinasi unik','Nilai':df.experiment_id.nunique()},{'Item':'Jumlah #CPURUN valid','Nilai':len(cr)},{'Item':'Jumlah #CPUTS','Nilai':len(ts)},{'Item':'Ekspektasi sampel (360×5×100)','Nilai':180000}])
    # Output dipisah per lampiran sesuai permintaan: satu file Excel untuk setiap lampiran.
    outdir=Path(a.out).parent if Path(a.out).suffix.lower()=='.xlsx' else Path(a.out)
    outdir.mkdir(parents=True,exist_ok=True)
    stem=Path(a.out).stem if Path(a.out).suffix.lower()=='.xlsx' else 'Rekap'
    outputs={
        'Lampiran_2.xlsx': {'Lampiran 2': app2},
        'Lampiran_3.xlsx': {'CPU Kombinasi': app3, 'Deret Waktu': app3ts},
        'Lampiran_4.xlsx': {'Kalibrasi': cal, 'Verifikasi': validation},
        'Audit_Data.xlsx': {'Audit Data': audit},
    }
    for filename, sheets in outputs.items():
        target=outdir / filename
        with pd.ExcelWriter(target,engine='openpyxl') as w:
            for sheet_name, frame in sheets.items():
                frame.to_excel(w, sheet_name=sheet_name, index=False)
            for ws in w.book.worksheets:
                ws.freeze_panes='A2'; ws.auto_filter.ref=ws.dimensions
                for col in ws.columns:
                    letter=col[0].column_letter
                    width=min(max(max(len(str(x.value or '')) for x in col)+2,12),30)
                    ws.column_dimensions[letter].width=width
        print(f'Dibuat: {target}')
    print(f'OK: output per lampiran | sesi={sid} | sampel={len(df):,} | kombinasi={df.experiment_id.nunique()} | CPURUN={len(cr)} | CPUTS={len(ts)}')
if __name__=='__main__': main()
