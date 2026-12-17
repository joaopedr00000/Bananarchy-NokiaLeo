"""Decode EDL progress events without interpreting arbitrary percentages."""
import re

def decode_progress(line):
    line=line.strip()
    m=re.fullmatch(r"LEO_PROGRESS ([0-9]{1,18}) ([0-9]{1,18})",line)
    if m:
        done,total=map(int,m.groups())
        if 0<=done<=total and total>0:
            return ("progress",done,total)
        return None
    if line.startswith("LEO_STAGE "):
        return ("stage",line[10:][:180])
    for pattern,label in (
        (r"\[\*\] Waiting for .* in EDL mode", "Waiting for EDL device"),
        (r"\[\+\] (?:Qualcomm QDLoader connected|USB EDL device connected)", "Negotiating Sahara"),
        (r"\[\*\] Uploading Firehose programmer", "Uploading Firehose"),
        (r"\[\*\] Connecting to Firehose", "Connecting Firehose"),
        (r"\[\*\] Reading GPT", "Reading GPT"),
        (r"\[\*\] Full eMMC user-area backup", "Backing up entire eMMC"),
    ):
        if re.match(pattern,line):
            return ("stage",label)
    for pattern,label in (
        (r"\[\*\] Backing up '([^']+)'","Backing up"),
        (r"\[\*\] Flashing '([^']+)'","Flashing"),
        (r"\[\*\] Verifying '([^']+)'","Verifying"),
    ):
        m=re.match(pattern,line)
        if m:
            return ("stage",label+" "+m.group(1))
    return None

def format_progress(done,total):
    return f"{100*done/total:.1f}% — {done/1048576:,.2f} / {total/1048576:,.2f} MiB"
