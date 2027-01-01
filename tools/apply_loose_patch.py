#!/usr/bin/env python3
"""Apply a git-style patch where new files lack 'new file mode' headers.

For each 'diff --git a/X b/Y' block:
- if Y does not exist: create it with the '+' lines of the block (whole file)
- if Y exists: delegate that block to `patch -p1 --fuzz=3` (non-interactive)
Usage: apply_loose_patch.py <patchfile>   (run from repo root)
"""
import os, re, subprocess, sys, tempfile

def main():
    patch_path = sys.argv[1]
    root = os.getcwd()
    text = open(patch_path, encoding='utf-8', errors='replace').read()
    blocks = re.split(r'(?m)^diff --git ', text)
    applied, created, failed = 0, 0, []
    for b in blocks:
        if not b.strip():
            continue
        m = re.match(r'a/(\S+) b/(\S+)', b)
        if not m:
            continue
        src, dst = m.group(1), m.group(2)
        lines = b.splitlines()
        # find --- / +++ header
        try:
            i_old = next(i for i, l in enumerate(lines) if l.startswith('--- '))
            i_new = next(i for i, l in enumerate(lines) if l.startswith('+++ '))
        except StopIteration:
            continue
        target = os.path.join(root, dst)
        if not os.path.exists(target):
            # new file: content = lines after +++ that start with '+'
            content = []
            for l in lines[i_new + 1:]:
                if l.startswith('@@'):
                    continue
                if l.startswith('+'):
                    content.append(l[1:])
                elif l.startswith('\\'):
                    continue
                # context lines (space) and '-' lines only matter for existing files
            os.makedirs(os.path.dirname(target), exist_ok=True)
            open(target, 'w').write('\n'.join(content) + '\n')
            created += 1
            print(f'CREATE {dst} ({len(content)} lines)')
        else:
            # existing file: write this single block to temp and let patch handle it
            with tempfile.NamedTemporaryFile('w', suffix='.patch', delete=False) as tf:
                tf.write('diff --git ' + b)
                tmp = tf.name
            r = subprocess.run(['patch', '-p1', '--fuzz=3', '-f', '-r', '/dev/null', tmp],
                               cwd=root, capture_output=True, text=True)
            os.unlink(tmp)
            if r.returncode == 0:
                applied += 1
                print(f'PATCH  {dst}')
            else:
                failed.append(dst)
                print(f'FAIL   {dst}: {r.stdout.strip()[:200]}')
    print(f'\nSummary: {applied} patched, {created} created, {len(failed)} failed')
    if failed:
        print('Failed:', failed)

if __name__ == '__main__':
    main()
