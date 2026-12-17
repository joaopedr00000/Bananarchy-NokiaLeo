#!/usr/bin/env python3
"""Derive a Brazilian Portuguese catalog from Luxferre's existing complete pt PO.
Only translated strings are adapted; keys, format tokens and other languages remain intact.
"""
import re
import subprocess
from pathlib import Path

root=Path(__file__).resolve().parents[1]
src=root/"po/pt.po"
out=root/"prebuilt/i18n/usr/share/locale/pt_BR/LC_MESSAGES/bananarchy.mo"
# Common PT-PT vocabulary in the upstream UI, including inflected forms.
terms={
    "ficheiro":"arquivo","ficheiros":"arquivos","ecrã":"tela","ecrãs":"telas",
    "utilizador":"usuário","utilizadores":"usuários","telemóvel":"celular",
    "telemóveis":"celulares","palavra-passe":"senha","palavras-passe":"senhas",
    "registo":"registro","registos":"registros","contacto":"contato","contactos":"contatos",
    "predefinido":"padrão","predefinida":"padrão","predefinidos":"padrão",
    "definições":"configurações","definição":"configuração","ligação":"conexão",
    "ligações":"conexões","aceder":"acessar","guardar":"salvar","guardado":"salvo",
    "guardada":"salva","guardados":"salvos","guardadas":"salvas","guardar-se":"salvar-se",
    "eliminar":"excluir","eliminado":"excluído","eliminada":"excluída",
    "eliminados":"excluídos","eliminadas":"excluídas","descarregar":"baixar",
    "descarregado":"baixado","descarregada":"baixada","detetado":"detectado",
    "detetada":"detectada","detetar":"detectar","detetar-se":"detectar-se",
    "detecção":"detecção","actualizar":"atualizar","actualização":"atualização",
    "seleccionar":"selecionar","selecção":"seleção","receção":"recepção",
    "cifrado":"criptografado","cifrada":"criptografada","cifrados":"criptografados",
    "cifradas":"criptografadas","cifragem":"criptografia","alargado":"detalhado",
    "auricular":"fone de ouvido","auscultadores":"fones de ouvido",
    "correio eletrónico":"e-mail","correio electrónico":"e-mail",
    "banda desenhada":"quadrinhos","ficheiro áudio":"arquivo de áudio",
}
pattern=re.compile(r"(?<![\w-])("+"|".join(re.escape(x) for x in sorted(terms,key=len,reverse=True))+r")(?![\w-])",re.I)
def adapt(match):
    word=match.group(0)
    value=terms[word.lower()]
    return value.upper() if word.isupper() else value[:1].upper()+value[1:] if word[:1].isupper() else value
def convert(text):
    lines=[]
    translated=False
    for line in text.splitlines():
        if line.startswith("msgstr"):
            translated=True
        elif not line.startswith('"'):
            translated=False
        if translated:
            line=pattern.sub(adapt,line)
            line=line.replace("Language: pt\\n","Language: pt_BR\\n")
        lines.append(line)
    return "\n".join(lines)+"\n"
if __name__=="__main__":
    import tempfile
    out.parent.mkdir(parents=True,exist_ok=True)
    with tempfile.TemporaryDirectory() as td:
        p=Path(td)/"pt_BR.po"
        p.write_text(convert(src.read_text(encoding="utf-8")),encoding="utf-8")
        subprocess.run(["msgfmt","--check","--check-format","-o",str(out),str(p)],check=True)
    print("Brazilian Portuguese catalog built from upstream pt.po")
