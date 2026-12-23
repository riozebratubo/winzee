"""Prints what winzee.db holds that differs from the defaults (the `setting`
table) and how many rows its other tables have. Read-only.

    python tools/show_settings.py
"""
import os
import sqlite3

path = os.path.join(os.environ['LOCALAPPDATA'], 'winzee', 'winzee.db')
db = sqlite3.connect('file:' + path.replace('\\', '/') + '?mode=ro', uri=True)
for key, value in db.execute('SELECT key, value FROM setting ORDER BY key'):
    print('%-32s %s' % (key, value))
print()
for (name,) in db.execute("SELECT name FROM sqlite_master WHERE type = 'table' ORDER BY name"):
    print('%-16s %d rows' % (name, db.execute('SELECT COUNT(*) FROM "%s"' % name).fetchone()[0]))
