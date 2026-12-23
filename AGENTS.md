# Consignes pour tous les projets du dépôt

Après chaque modification cohérente du programme réalisée par Codex, sauf demande contraire de l’utilisateur, effectuer les opérations suivantes sans redemander confirmation.

1. Vérifier les changements et exécuter les tests pertinents, dont la compilation du sketch modifié si possible. Corriger les erreurs introduites avant publication. Ne pas téléverser sur une carte sans demande.
2. Examiner le diff et indexer uniquement les changements liés à la tâche. Préserver les modifications indépendantes, y compris celles déjà indexées. Ne jamais publier de secrets, de fichiers wifi_local.h, de captures privées ou de fichiers de compilation.
3. Créer un commit par modification fonctionnelle avec un court résumé en français de ce qui a changé. Regrouper les fichiers liés dans le même commit.
4. Pousser ce commit vers la branche correspondante sur origin (main par défaut), sans forcer. Vérifier que le commit est présent sur GitHub.
5. Dans la réponse, résumer les changements et les vérifications, donner le lien du commit et préciser si le push a réussi. En cas de blocage, conserver le travail local et expliquer ce qui reste à faire.

## Versions et documentation

Pour chaque modification du programme, avant les tests et le commit, appliquer ces règles.

- Incrémenter une fois par commit fonctionnel la version du sketch concerné au format MAJEURE.MINEURE.CORRECTIF. Utiliser firmwareVersion comme référence. Passer au correctif suivant pour une correction ou un ajustement, à la mineure suivante pour une fonctionnalité compatible et à la majeure suivante pour une rupture de compatibilité. Remettre à zéro les composantes inférieures.
- Vérifier les numéros affichés par le programme, notamment dans le moniteur série et le tableau de bord. Conserver les versions indépendantes des autres sketches.
- Mettre à jour README.md à la racine avec la version courante du projet concerné, les instructions impactées et une entrée en tête de l’historique qui résume les changements en français. Préserver les entrées antérieures.
- Avant publication, vérifier que les versions du code et du README concordent. Inclure le code et le README dans le même commit, avec le numéro de version dans le titre. Indiquer la nouvelle version dans la réponse.
- Une modification limitée à la documentation ou aux consignes ne change pas la version du programme.
