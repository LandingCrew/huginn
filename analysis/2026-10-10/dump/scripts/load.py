"""Load the 21:16 dump into a pickle (all columns as str). Runs at idle priority."""
import ctypes, sys, pandas as pd
ctypes.windll.kernel32.SetPriorityClass(ctypes.windll.kernel32.GetCurrentProcess(), 0x40)
D = r'C:\Users\psuba\huginn\analysis\2026-10-10\dump'
df = pd.read_csv(D + r'\Huginn_All-20261010-2116.csv', dtype=str, keep_default_na=False, encoding='utf-8', encoding_errors='replace')
# forward-fill per-item columns (inScope, slotClass, cap only on first row)
df['row'] = range(len(df))
first = df['inScope'] != ''
df['item_inScope'] = df['inScope'].where(first).ffill()
df['item_cap'] = df['cap'].where(first).ffill()
df['item_slotClass'] = df['slotClass'].where(first).ffill()
# careful: ffill across items only valid since the first row of each item has inScope set (0 or 1)
df.to_pickle(D + r'\work\dump.pkl')
print(len(df), df['formID'].nunique(), (first).sum())
print(df['kind'].value_counts())
print(df['effectRoute'].value_counts())
print(df['effectKept'].value_counts())
print(df.loc[first,'inScope'].value_counts())
