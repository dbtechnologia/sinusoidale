# Como instalar o Sinusoïdale 1.4.0

Os arquivos estão na pasta `pacotes/`. O código-fonte completo está na raiz deste repositório.
(Os arquivos da versão 1.2.1 continuam na raiz para quem precisar deles.)

## Ubuntu (20.04 ou mais novo) e Debian (11 ou mais novo)
No terminal, dentro da pasta `pacotes/`:

- PC de 64 bits (quase todos):  `sudo apt install ./sinusoidale_1.4.0_amd64.deb`
- PC de 32 bits:                `sudo apt install ./sinusoidale_1.4.0_i386.deb`

O apt baixa sozinho as bibliotecas que faltam. Depois, abra pelo menu de aplicativos ou com `sinusoidale`.
Para remover: `sudo apt remove sinusoidale`.

## FreeBSD e pouOS (amd64 ou i386)
Baixe `pacotes/sinusoidale-1.4.0.tar.gz` e rode como root:

```sh
tar xzf sinusoidale-1.4.0.tar.gz
cd sinusoidale-1.4.0
sh packaging/freebsd/build-pkg.sh
```

O script instala as dependências com `pkg`, compila, roda o teste automático, gera `sinusoidale-1.4.0.pkg` e o instala.
Esse `.pkg` pode ser copiado para outros FreeBSD da mesma versão e arquitetura e instalado com `pkg add ./sinusoidale-1.4.0.pkg`.
Para remover: `pkg delete sinusoidale`.

## Primeiro uso
Abra **Arquivo → Projeto de demonstração** e aperte **Espaço**. Para escolher a placa de som, vá em **Arquivo → Preferências**.
Plugins gratuitos recomendados: veja o `README.md`.
