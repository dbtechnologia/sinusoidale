# Como instalar o Sinusoïdale 1.2.1

## Ubuntu (20.04 ou mais novo) e Debian (11 ou mais novo)
Baixe o pacote do seu computador e rode no terminal, dentro da pasta do arquivo:

- PC de 64 bits (quase todos):  `sudo apt install ./sinusoidale_1.2.1_amd64.deb`
- PC de 32 bits:                `sudo apt install ./sinusoidale_1.2.1_i386.deb`

O apt baixa sozinho as bibliotecas que faltam. Depois, abra pelo menu de aplicativos ou com `sinusoidale`.
Para remover: `sudo apt remove sinusoidale`.

## FreeBSD (13 ou 14, amd64 ou i386)
Baixe `sinusoidale-1.2.1.tar.gz` e rode como root:

```sh
tar xzf sinusoidale-1.2.1.tar.gz
cd sinusoidale-1.2.1
sh packaging/freebsd/build-pkg.sh
```

O script instala as dependências com `pkg`, compila, roda o teste automático, gera `sinusoidale-1.2.1.pkg` e o instala. Esse `.pkg` pode ser copiado para outros FreeBSD da mesma versão e arquitetura e instalado com `pkg add ./sinusoidale-1.2.1.pkg`.
Para remover: `pkg delete sinusoidale`.

## Primeiro uso
Abra **Arquivo → Projeto de demonstração** e aperte **Espaço**. Para escolher a placa de som, vá em **Arquivo → Preferências**.
