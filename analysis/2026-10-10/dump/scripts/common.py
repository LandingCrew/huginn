import ctypes, csv, pandas as pd
_h = ctypes.windll.kernel32.GetCurrentProcess(); ctypes.windll.kernel32.SetPriorityClass(_h, 0x40); ctypes.windll.kernel32.SetProcessAffinityMask(_h, 0xF)
pd.set_option('display.width', 250); pd.set_option('display.max_columns', 40); pd.set_option('display.max_colwidth', 90); pd.set_option('display.max_rows', 400)
R = r'C:\Users\psuba\huginn'
D = R + r'\analysis\2026-10-10\dump'
W = D + r'\work'
EFF = list(csv.DictReader(open(R + r'\docs\architecture\9-data\effects.csv', encoding='utf-8')))
NEEDS = list(csv.DictReader(open(R + r'\docs\architecture\9-data\needs.csv', encoding='utf-8')))
COLINFO = {e['id']: e for e in EFF}
def split_ids(s):
    return [x.strip() for x in s.replace(',', ';').split(';') if x.strip()]
PAIRS = {e['id']: split_ids(e['obvious_needs']) for e in EFF}
def load():
    df = pd.read_pickle(W + r'\dump.pkl')
    df['kindx'] = df['kind']
    df.loc[(df.kind == 'Weapon') & (df.weaponType == '8'), 'kindx'] = 'Staff'
    return df
def parse_cap(s):
    out = {}
    if not s: return out
    for part in s.split(';'):
        if '=' in part:
            k, v = part.split('=', 1)
            try: out[k] = float(v)
            except ValueError: pass
    return out
def hexi(s):
    try: return int(s, 16)
    except Exception: return 0
