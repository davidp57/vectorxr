# VectorXR : fork davidp57/vectorxr

@AGENTS.md

## Ce fichier reste sur le fork

**Ne jamais envoyer ce `CLAUDE.md` chez DienerTech.**
Il vit seulement sur `zip` et sur les branches qui y reviennent.

- Jamais sur `master`, ni sur une branche `feat/…` : ces branches peuvent servir à une PR chez DienerTech.
- Ne jamais merger `zip` dans une branche `feat/…`, ni ouvrir une PR chez DienerTech depuis `zip` ou une branche qui en vient.
- Créer une PR avec `--repo davidp57/vectorxr --base zip` : par défaut, `gh` peut viser le dépôt parent.
- Un hook `pre-push` local au clone refuse ces envois. Ne pas le contourner avec `--no-verify`. Il ne voit pas les PR ouvertes chez DienerTech depuis une branche déjà poussée.

## Wiki des projets

Règles du wiki, version 2026-12-28c.
Wiki : dépôt privé `davidp57/wiki-projets`, clone habituel `D:\dev\wiki-projets` ; règles complètes dans son `CLAUDE.md`, section « Règles de gestion imposées aux sessions de projet ».
**Ce dépôt est public : ne rien y recopier du wiki, ni dans un fichier, ni dans un commit, une PR ou une issue.**

- **Trouver ses pages** : dans le wiki, `grep -rl "davidp57/vectorxr" wiki/projets`, puis garder celles qui le déclarent dans leur en-tête `depots:`. S'il n'y en a aucune, le dire au mainteneur dès le début et proposer d'en créer une depuis `wiki/projets/_modele/index.md`, `depots:` renseigné ; ne la créer qu'avec son accord.
- **Au début** : `git pull` sur le wiki ; si ses règles sont plus récentes que la version notée ici, le dire et proposer la mise à jour. Lire les pages du projet ; une doc ou une page de `wiki/sujets/` seulement si son `resume:` touche au travail du jour. Rappeler ce qui, dans « À faire », est en retard, bloqué ou lié à la demande.
- **À la fin**, seulement si une décision a été prise, si quelque chose de réutilisable a été appris ou si « À faire » a changé : mettre à jour la page, une doc ou une règle de `sujets/`, ajouter une ligne à `log.md`, `git pull --rebase`, pousser sur `main`. Sinon, ne rien écrire.
- **Ici** : une feature et son avancement vivent dans sa PR (sur le fork, ou chez DienerTech) : le fork n'a pas d'issues. Règles de code dans `AGENTS.md`, contributions dans `CONTRIBUTING.md`. Branches, compilation et mise à jour depuis DienerTech : mémoire `fork-zip-workflow.md` du projet.
- **Dans le wiki** : ce que le mainteneur doit faire lui-même (essayer dans le casque, répondre à DienerTech, décider de proposer une feature) et les décisions sur le fork. Une PR y tient en une ligne de renvoi.
- **Forme** : `type:` et `resume:` (une phrase) sur toute page ; page d'entrée d'environ 100 lignes, détail dans `docs/` ; « À faire » sans numéro ni date ; « État » sans version, nombre de tickets ni date de release ; `index.md` à la racine est généré, ne pas le modifier. Avant de committer le retrait d'une ligne de « À faire », dire pourquoi (fait, PR, obsolète), et garder une trace de l'idée si elle reste valable.
- **Fond** : le code, le README et les PR font référence, le wiki n'en recopie rien ; aucun secret, pas de journal de session brut. Une règle DCS non évidente porte un statut (`etabli`, `suppose`, `contredit`), sa vérification, la version de DCS et la date.
