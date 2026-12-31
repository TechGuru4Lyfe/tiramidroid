#!/usr/bin/env bash
# tiramidroid'i GitHub'a yükler: depo, imza anahtarı, kod ve APK'yı derleyen sürüm etiketi. Yeniden çalıştırmak güvenlidir.
set -euo pipefail
cd "$(dirname "$0")"
VER=v0.1
OWNER="${TIRA_OWNER:-TechGuru4Lyfe}"; REPO="$OWNER/tiramidroid"
for c in git gh openssl base64; do command -v "$c" >/dev/null || { echo "Eksik program: $c  (sudo apt install $c)"; exit 1; }; done
gh auth status >/dev/null 2>&1 || { echo "Önce giriş yap: gh auth login"; exit 1; }
ME="$(gh api user --jq .login)"
if [[ "${ME,,}" != "${OWNER,,}" ]]; then
  echo "gh şu an '$ME' hesabında, depo ise '$OWNER' altında açılacak."
  echo "Hesap değiştir: gh auth switch  (ya da: gh auth login)"; exit 1
fi
MAIL="$(gh api user --jq '"\(.id)+\(.login)@users.noreply.github.com"')"
echo "$REPO HERKESE AÇIK olarak yayımlanacak: kaynak kodu ve imzalı APK."
read -rp "Devam edilsin mi? (e/h) " a; [[ "$a" == [eE]* ]] || exit 0

# iş akışı dosyası göndermek bu izni ister
STATUS="$(gh auth status 2>&1 || true)"
[[ "$STATUS" == *workflow* ]] || gh auth refresh -h github.com -s workflow
gh auth setup-git

[[ -d .git ]] || git init -q -b main
git config user.name TechGuru4Lyfe; git config user.email "$MAIL"
chmod +x gradlew engine/build.sh gl/build.sh publish.sh
git add -A
git diff --cached --quiet || git commit -qm "tiramidroid ${VER#v}"

gh repo view "$REPO" >/dev/null 2>&1 || gh repo create "$REPO" --public --description "Android 13 Tiramisu in an ordinary Android app. No root."
git remote get-url origin >/dev/null 2>&1 || git remote add origin "https://github.com/$REPO.git"

DIR="${TIRA_KEY_DIR:-$HOME/tiramidroid-anahtar}"; KEY="$DIR/tiramidroid.p12"; PASS="$DIR/parola.txt"
if [[ -f "$KEY" && -f "$PASS" ]]; then echo "Var olan anahtar kullanılıyor: $KEY"
else
  ( umask 077; mkdir -p "$DIR"
    openssl rand -hex 24 > "$PASS"
    openssl req -x509 -newkey rsa:3072 -nodes -sha256 -days 10950 -subj "/CN=TechGuru4Lyfe" -keyout "$DIR/k.pem" -out "$DIR/c.pem" 2>/dev/null
    openssl pkcs12 -export -name tiramidroid -inkey "$DIR/k.pem" -in "$DIR/c.pem" -out "$KEY" -passout "file:$PASS"
    rm -f "$DIR/k.pem" "$DIR/c.pem" )
  echo "Anahtar oluşturuldu: $KEY"
fi
base64 "$KEY" | tr -d '\n' | gh secret set TIRA_KEYSTORE_B64 -R "$REPO"
tr -d '\n' < "$PASS" | gh secret set TIRA_KEY_PASSWORD -R "$REPO"

git push -u origin main
git rev-parse -q --verify "refs/tags/$VER" >/dev/null || git tag "$VER"
git push origin "$VER"
echo
echo "Kod yüklendi. APK şimdi GitHub'da derleniyor: https://github.com/$REPO/actions"
echo "Bitince burada görünür: https://github.com/$REPO/releases"
echo "ÖNEMLİ: $DIR klasörünü yedekle, kimseyle paylaşma. Kaybolursa uygulamaya güncelleme çıkaramazsın."
