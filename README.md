# textsearch_ja

[![CI](https://github.com/tsuchida/textsearch_ja/actions/workflows/ci.yml/badge.svg)](https://github.com/tsuchida/textsearch_ja/actions/workflows/ci.yml)

MeCab による形態素解析を使った、PostgreSQL 用の日本語全文検索拡張です。

このリポジトリは個人がメンテナンスしている非公式フォークです。
NTT および oknj 氏とは関係がなく、無保証です。

## 由来

1. 本家: NTT OSS センターによる pgFoundry のプロジェクト。最終リリースは 9.0.0。pgFoundry は閉鎖済み。
2. oknj フォーク: `github.com/oknj/textsearch_ja`(2014〜2018 年)。PostgreSQL 9.1 以降と
   `CREATE EXTENSION` に対応。このリポジトリは GitHub から削除されている。
3. このフォーク: oknj フォークの全履歴を Software Heritage から復元したもの。
   - スナップショット: `swh:1:snp:ab2b69424ad325d634120a3860b087df8e4c19d7`
   - 復元したコミット、ブランチ、タグは書き換えていない。新しい変更は `master` の上に積む。

## 動作確認

Docker の `postgres:17` / `18` / `19` イメージ(Debian trixie)でのビルドと回帰テストを、
GitHub Actions(x86_64)で実行している。
2026-12 時点で、arm64 でも同じイメージでビルド、回帰テスト、基本動作
(`CREATE EXTENSION`、分かち書き、GIN インデックス検索)を確認した。

手元で回帰テストを実行するには、リポジトリのルートで次のコマンドを使う。

    docker run --rm -v "$PWD:/src:ro" postgres:17 bash /src/ci/test.sh

UniDic で実行するには、`docker run` に `-e DICT=unidic` を加える。

## ビルド

必要なパッケージ(Debian): `build-essential` `mecab` `libmecab-dev` `mecab-ipadic-utf8`
`postgresql-server-dev-<メジャー番号>`

    make && make install

    CREATE EXTENSION textsearch_ja;
    SELECT to_tsvector('pg_catalog.japanese', '今日は東京都で会議を行いました');

拡張バージョン `9.6` で作成済みのデータベースは、次の文で `42` に更新できる(中身の変更はない)。

    ALTER EXTENSION textsearch_ja UPDATE;

拡張バージョン `42` からの更新も同じ文でよい。`43` では、使用中の辞書を確認する関数
`ja_dictionary_info()` が増える。

## 辞書

MeCab の設定(`mecabrc` の `dicdir`)で選ばれている辞書を使う。次の形式に対応していて、
どちらの形式かは接続ごとに自動で判別する。それ以外の形式の辞書では、エラーになる。

| 形式 | 文字コード | 動作を確認した辞書 |
|---|---|---|
| IPA辞書 | UTF-8, EUC-JP | `mecab-ipadic-utf8`, `mecab-ipadic`, `mecab-naist-jdic` |
| UniDic | UTF-8 | `unidic-mecab` 3.1.1, [現代書き言葉UniDic](https://clrd.ninjal.ac.jp/unidic/) 2025.12 |

UniDic は IPA辞書より新しく語彙も多いが、次の違いがある。

- 単語の区切りが短い。たとえば「日本語」は「日本」と「語」に分かれる。
- `ja_analyze()` の品詞や活用は UniDic の体系で返る。

MeCab のユーザー辞書も使える。使用中の辞書と同じ形式で作ること。

使用中の辞書は、スーパーユーザーで次の文を実行すると確認できる。

    SELECT * FROM ja_dictionary_info();

**辞書を変更したときは、接続し直したうえで、保存済みの `tsvector` 列を再計算し、
`to_tsvector()` を使った式インデックスを `REINDEX` すること。** 単語の区切りが変わるため、
古い辞書で作ったインデックスのままでは、エラーにならずに検索漏れが起きる。

`mecabrc` はサーバー全体で共有される。MeCab を使うほかのプログラムに影響を与えずに
PostgreSQL の辞書だけを変えるには、専用の設定ファイルを作り、PostgreSQL サーバーの
環境変数 `MECABRC` でそのパスを指定する。Debian では `unidic-mecab` をインストールすると
既定の辞書が UniDic に切り替わることがある。`update-alternatives --config mecab-dictionary`
で元に戻せる。

## Docker で使う

公式の postgres イメージに組み込む例が `examples/Dockerfile` にある。リポジトリのルートで実行する。

    docker build -f examples/Dockerfile -t postgres-textsearch-ja .

PostgreSQL のメジャーバージョンは `--build-arg PG_MAJOR=18` のように指定できる(既定は 17)。
UniDic を使う例は `examples/Dockerfile.unidic` にある。
拡張はイメージに入るだけなので、使うデータベースごとに `CREATE EXTENSION textsearch_ja;` を実行する。

## 使い方

`doc/textsearch_ja.html`(本家のドキュメント)を参照。

## ライセンス

`COPYRIGHT.textsearch_ja`(BSD 3 条項、NTT)と `debian/copyright`(PostgreSQL ライセンスと記載)を参照。
両者の表記には食い違いがあるが、元のまま残している。
