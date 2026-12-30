#!/usr/bin/python3
"""Optional SIM lookup for LEO. Never activate a bearer or modify an existing profile."""
import json
import re
import subprocess as sp
from pathlib import Path
import xml.etree.ElementTree as ET

DB = Path("/usr/share/mobile-broadband-provider-info/serviceproviders.xml")


def lookup(db, code):
    if not re.fullmatch(r"[0-9]{5,6}", code):
        return
    for gsm in db.iter("gsm"):
        if not any(n.get("mcc", "") + n.get("mnc", "") == code for n in gsm.findall("network-id")):
            continue
        for a in gsm.findall("apn"):
            apn = a.get("value", "")
            if not re.fullmatch(r"[a-zA-Z0-9.-]{1,100}", apn) or apn.lower() in ("ims", "mms", "sos"):
                continue
            if a.find("usage[@type='internet']") is not None:
                return apn, a.findtext("username", ""), a.findtext("password", "")


def command(*args):
    return sp.check_output(args, text=True, timeout=12, stderr=sp.DEVNULL)


def mm(*args):
    return json.loads(command("mmcli", "-J", *args))


def active_sim():
    sims = []
    for modem in mm("-L")["modem-list"]:
        sim = mm("-m", modem)["modem"]["generic"]["sim"]
        if isinstance(sim, str) and sim.startswith("/org/"):
            sims.append(sim)
    if len(sims) == 1:
        return sims[0], mm("-i", sims[0])["sim"]["properties"]["operator-code"]


def configured():
    return "gsm" in command("nmcli", "-t", "-f", "TYPE", "connection", "show").splitlines()


def setup():
    if configured():
        return "Perfil GSM existente preservado. Confira em Redes."
    sim = active_sim()
    if not sim:
        return "Selecione um SIM ativo e tente novamente."
    profile = lookup(ET.parse(DB), sim[1])
    if not profile:
        return "APN não encontrado. Use o editor manual em Redes."
    apn, user, password = profile
    choice = sp.run(["dmenu", "-i", "-p", "APN: " + apn], text=True,
                    input="Cancelar\nCriar perfil\n", capture_output=True)
    if choice.returncode or choice.stdout.strip() != "Criar perfil":
        return
    if configured() or active_sim() != sim:
        return "SIM ou perfil mudou. Nenhum perfil criado."
    args = ["nmcli", "connection", "add", "type", "gsm", "ifname", "*", "con-name", apn,
            "connection.autoconnect", "no", "gsm.apn", apn, "gsm.sim-operator-id", sim[1]]
    if sim[1] == "72402" and apn == "tim.br":
        args.extend(["ipv4.method", "auto", "ipv6.method", "ignore"])
    for key, value in [("gsm.username", user), ("gsm.password", password)]:
        if value:
            args.extend([key, value])
    command(*args)
    return "Perfil criado. Abra Redes → Cell/APN e ative os dados."


if __name__ == "__main__":
    try:
        message = setup()
    except (OSError, KeyError, TypeError, ValueError, ET.ParseError, sp.SubprocessError):
        message = "Falha ao consultar o SIM ou criar o perfil. Confira Redes."
    if message:
        sp.run(["notify-send", "APN", message], check=False)
